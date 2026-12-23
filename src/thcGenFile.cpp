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
 */

#include "config.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <locale>
#include <limits>
#include <sstream>

#include "think.h"
#include "thDspParser.h"
#include "thLexer.h"
#include "thUnits.h"

#include "thcPlugin.h"
#include "thcScheduler.h"
#include "thcGenFile.h"
#include "thcNodeHost.h"
#include "thTuning.h"
#include "thcIntervals.h"
#include "thcEuclid.h"

thcGenLoader::thcGenLoader (const std::map<std::string, thcPlugin *> &plugins)
    : plugins_(plugins), pos_(0), meter_(4),
      sawSection_(false), sawBarStart_(false), sawSectionEnd_(false),
      sawCue_(false),
      hasSeed_(false), seed_(0), channelLimit_(TH_ENGINE_CHANNELS)
{
}

void
thcGenLoader::error (int line, const std::string &msg)
{
    std::ostringstream s;

    s << path_ << ":" << line << ": " << msg;
    errors_.push_back(s.str());
}

void
thcGenLoader::warning (int line, const std::string &msg)
{
    std::ostringstream s;

    s << path_ << ":" << line << ": warning: " << msg;
    warnings_.push_back(s.str());
}

/* ---- pitch names ------------------------------------------------------ */

/* A resolved preset, in the form a plugin reads: "res=0.8,fmin=0.06".
 *
 * %.9g rather than a fixed precision: a float round-trips exactly at nine
 * significant digits, and a preset that came back as 0.059999999 after a
 * morph had interpolated between two of them would be a bug nobody would
 * think to look for here. */
static std::string
presetToString (const std::vector<std::pair<std::string, double> > &vec)
{
    std::ostringstream s;

    for (size_t i = 0; i < vec.size(); i++)
    {
        char num[32];

        std::snprintf(num, sizeof(num), "%.9g", vec[i].second);

        if (i)
            s << ",";

        s << vec[i].first << "=" << num;
    }

    return s.str();
}

static std::string
noteListToString (const std::vector<int> &notes)
{
    std::ostringstream s;

    for (size_t i = 0; i < notes.size(); i++)
    {
        if (i)
            s << ",";
        s << notes[i];
    }

    return s.str();
}

/* ---- lexing ----------------------------------------------------------- */

bool
thcGenLoader::lex (const std::string &path, std::vector<Token> &out)
{
    /* Binary for the same reason thcGenEdit reads binary: the tokens
       carry byte offsets into the file as it sits on disk, and text
       mode on Windows would shift every offset by one per line. */
    if (text_ != NULL)
        source_ = *text_;
    else
    {
        std::ifstream in(path.c_str(), std::ios::binary);

        if (!in)
        {
            error(0, "cannot open file");
            return false;
        }

        source_.assign(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
    }

    const std::string &text = source_;

    std::string err;
    int errLine = 0;

    if (!thWordTokenize(text, out, err, errLine, &raw_))
    {
        error(errLine, err);
        return false;
    }

    return true;
}

/* 60 -> "C4". Flats on the black keys -- Ab3, not G#3 -- because that is
 * how the shipped piece spells them, and a writer that changes the
 * spelling of a pitch nobody edited has edited it anyway. */
std::string
thcGenLoader::noteName (int midi)
{
    static const char *names[12] = {
        "C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B"
    };

    if (midi < 0 || midi > 127)
        return "";

    std::ostringstream s;

    s << names[midi % 12] << (midi / 12 - 1);

    return s.str();
}

/* ---- token stream helpers --------------------------------------------- */

const thcGenLoader::Token &
thcGenLoader::peek (void) const
{
    return tokens_[pos_ < tokens_.size() ? pos_ : tokens_.size() - 1];
}

thcGenLoader::Token
thcGenLoader::take (void)
{
    Token t = peek();

    if (pos_ < tokens_.size() - 1)
        pos_++;

    return t;
}

bool
thcGenLoader::expectPunct (char c)
{
    const Token &t = peek();

    if (t.kind == Token::PUNCT && t.text[0] == c)
    {
        take();
        return true;
    }

    std::ostringstream s;

    s << "expected '" << c << "'";

    if (t.kind == Token::END)
        s << " before end of file";
    else
        s << " before '" << t.text << "'";

    error(t.line, s.str());
    return false;
}

/* The same idea one level in: recover to just past the next `;', or stop
 * at the `}' that ends the block. */
void
thcGenLoader::skipToNextInBlock (void)
{
    while (peek().kind != Token::END &&
           !(peek().kind == Token::PUNCT &&
             (peek().text[0] == ';' || peek().text[0] == '}')))
        take();

    if (peek().kind == Token::PUNCT && peek().text[0] == ';')
        take();
}

/* One mistake should read as one error, not as fifty knock-ons: skip to
 * the `;' that ends the statement, tracking block depth so a mistake
 * inside a chain body skips the body, not half the file. */
void
thcGenLoader::skipStatement (void)
{
    int depth = 0;

    while (peek().kind != Token::END)
    {
        Token t = take();

        if (t.kind == Token::PUNCT)
        {
            if (t.text[0] == '{')
                depth++;
            else if (t.text[0] == '}' && depth > 0)
                depth--;
            else if (t.text[0] == ';' && depth == 0)
                return;
        }
    }
}

/* ---- the grammar ------------------------------------------------------ */

bool
thcGenLoader::loadText (const std::string &text, const std::string &path,
                        thcScheduler *sched)
{
    text_ = &text;
    const bool ok = load(path, sched);
    text_ = NULL;

    return ok;
}

bool
thcGenLoader::load (const std::string &path, thcScheduler *sched)
{
    path_ = path;
    errors_.clear();
    warnings_.clear();
    tokens_.clear();
    scales_.clear();
    phrases_.clear();
    modes_.clear();
    motifs_.clear();
    rhythms_.clear();
    figures_.clear();
    formWork_ = formSteps_ = held_ = 0;
    chainTunings_.clear();
    presets_.clear();
    tunings_.clear();
    failedTunings_.clear();
    instruments_.clear();
    failedInstruments_.clear();
    instrumentLines_.clear();
    claimedChannels_.clear();
    pendingSinks_.clear();
    pendingNodeBinds_.clear();
    sectionLines_.clear();
    meter_ = 4;
    sawSection_ = false;
    sawBarStart_ = false;
    sawSectionEnd_ = false;
    sawCue_ = false;
    pos_ = 0;
    name_.clear();
    author_.clear();
    description_.clear();
    category_.clear();
    hasSeed_ = false;
    seed_ = 0;

    sched->stop();
    sched->clearChains();

    /* The hosts load every piece into one scheduler, and a piece with no
       `tempo' line is at the default, not at the last piece's. */
    sched->setTempo(120);

    if (!lex(path, tokens_))
        return false;

    /* From the start of the statement that failed, not from where it
       failed: a mistake inside an instrument's braces would otherwise skip
       to the next `;' in them and read the rest of the block as statements
       of its own, each one another error. */
    while (peek().kind != Token::END)
    {
        const size_t start = pos_;

        if (!parseStatement(sched))
        {
            pos_ = start;
            skipStatement();
        }
    }

    /* Channels, then the instruments themselves -- in that order and
       both after the parse, because an instrument cannot know its
       channel until every `channel = N' in the file has been read, and
       cannot be loaded onto one until it has one. Neither runs if the
       parse already failed: there is nothing to allocate for a file
       that is not going to load, and loading a graph on the strength of
       a piece with an error in it would put sound on a channel nobody
       asked for. */
    size_t applied = 0;

    if (errors_.empty() && allocateChannels(sched))
        while (applied < sched->instruments().size())
        {
            std::string why;

            if (!sched->applyInstrument(applied, why))
            {
                error(applied < instrumentLines_.size()
                      ? instrumentLines_[applied] : 0,
                      "instrument '" + sched->instruments()[applied].name +
                      "': " + why);

                /* Stop at the first one. The file is not going to load
                   now, and every instrument after this would be another
                   graph put on another channel for a piece nobody is
                   going to hear -- one wrong answer is easier to read
                   than five, and cheaper to take back.
                 *
                   Nothing to undo for this one: applyInstrument is all
                   or nothing, and a value refused after its graph was
                   loaded takes that graph back itself. Which is why
                   `applied' is an exact count of what is still up, and
                   the rollback below can be the obvious loop rather than
                   a loop plus a flag about the index it stopped on. */
                break;
            }

            applied++;
        }

    /* And the graph on the mix, after the instruments for the reason they
       come after the channels: it is the last thing the file says about
       where the sound goes. Applied even when the file declares none,
       because that is what takes the last piece's off. */
    bool master = false;

    if (errors_.empty())
    {
        std::string why;

        if (sched->applyMasterEffect(why))
            master = !sched->masterEffect().effect.empty();
        else
            error(0, "the master effect: " + why);
    }

    /* Not for a staged edit: its instruments are not on their channels
       yet, so the graph a sink would be checked against is the old one. */
    if (errors_.empty() && !sched->staging())
        checkSinkArgs(sched);

    if (errors_.empty())
        checkSections(sched);

    if (errors_.empty())
        bindNodes(sched);

    if (!errors_.empty())
    {
        /* A file with any error loads nothing.
         *
         * That was true of the chains from the first version of this
         * loader and briefly false of the channels: an instrument that
         * came up before a later one failed stayed up, silent, on a tab,
         * for a piece nobody was going to hear. So the ones that made it
         * are taken back before the chains are -- in reverse, which
         * costs nothing and is the order anyone reading this expects.
         *
         * One of them can refuse to go: unapplyInstrument returns false
         * when the audio thread could not be told, and then the graph is
         * still on that channel and still sounding. Said rather than
         * swallowed -- "the file loaded nothing" would be a lie, and the
         * one place a person would look for the truth is the same list
         * of errors that explains why the load failed at all. The
         * scheduler keeps the instrument and retries on its own clock;
         * this is only the telling. */
        if (master && !sched->unapplyMasterEffect())
            error(0, "the master effect is still on the mix; the audio "
                  "thread could not be told to drop it");

        while (applied > 0)
            if (!sched->unapplyInstrument(--applied))
                error(applied < instrumentLines_.size()
                      ? instrumentLines_[applied] : 0,
                      "instrument '" + sched->instruments()[applied].name +
                      "' is still on channel " +
                      std::to_string(sched->instruments()[applied].channel + 1)
                      + "; the audio thread could not be told to drop it, "
                      "and it will be retried");

        sched->clearChains();
        return false;
    }

    sched->setMeter(meter_);

    return true;
}

/* Every chain a section names, against the chains the file declares.
 *
 * A section names chains by name and is written above them, so the name
 * cannot be checked as it is read. Left unchecked it would be the
 * quietest mistake in the language: `section break 4 bars { kik = 0; }'
 * loads, plays, and does nothing at all -- the breakdown is four more
 * bars of everything, and nothing anywhere says why.
 */
void
thcGenLoader::checkSections (thcScheduler *sched)
{
    const std::vector<thcSection> &secs = sched->sections();

    for (size_t i = 0; i < secs.size(); i++)
    {
        const int line = i < sectionLines_.size() ? sectionLines_[i] : 0;

        for (size_t k = 0; k < secs[i].levels.size(); k++)
        {
            const std::string &want = secs[i].levels[k].first;
            bool found = false;

            for (size_t ci = 0; ci < sched->chainCount() && !found; ci++)
                found = sched->chain(ci)->name == want;

            if (!found)
                error(line, "section '" + secs[i].name + "' names '" +
                      want + "', which is not a chain in this piece");
        }

        /* And the knobs it sets, which may be declared below it. */
        for (const auto &k : secs[i].knobs)
            if (sched->knob(k.first) == NULL)
                error(line, "section '" + secs[i].name + "' sets @" +
                      k.first + ", which is not a knob in this piece");
    }
}

/* A sink bound to an instrument names a knob on a graph this piece just
 * loaded -- so unlike a `channel = N' sink, whose patch is somebody
 * else's business and may not even be loaded yet, this one can be
 * checked. And should be: the name is overwritten onto every event
 * passing through, and a knob the graph does not declare means
 * getChanArg returns NULL at delivery and the sink silently does
 * nothing, forever, a long way from the typo. The same argument the sink
 * parser already makes about `cut off' with a space in it, now that
 * there is something to check the name against.
 *
 * `*' is exempt: it means the events name their own targets, which are
 * a composer's business and not knowable here.
 */
void
thcGenLoader::checkSinkArgs (thcScheduler *sched)
{
    for (size_t i = 0; i < pendingSinks_.size(); i++)
    {
        const PendingSink &p = pendingSinks_[i];
        const thcInstrument *inst = sched->instrument(p.instrument);
        thcChain *c = sched->chain(p.chain);

        if (inst == NULL || c == NULL || p.sink >= c->sinks.size())
            continue;

        const thcSink &s = c->sinks[p.sink];

        if (!s.isChanarg() || s.namesItsOwn())
            continue;

        /* An instrument played over MIDI takes the names its `cc'
           statements map. Those are what the device hears; its dsp, where
           it has one, plays only where no port answers, and a name it
           does not declare is then simply not heard. */
        if (!inst->midi.empty())
        {
            bool mapped = false;

            for (const thcMidiCC &cc : inst->ccs)
                mapped = mapped || cc.name == s.chanarg;

            if (!mapped)
                error(p.line, "instrument '" + p.instrument + "' is played "
                      "over MIDI and maps no cc or bend called '" +
                      s.chanarg + "'");

            continue;
        }

        if (!sched->chanArgExists(inst->channel, s.chanarg))
        {
            /* Which of the two graphs the name was aimed at. `fx.mix' is
               the effect's, and naming the instrument's .dsp here would
               send the author to a file that was never going to declare
               it -- the same split, for the same reason, that
               thcScheduler::writeValues makes over an `effect' block's
               own values. The prefix comes off the quoted name too: what
               the author has to go and read is `mix' in the effect. */
            const size_t plen = strlen(TH_EFFECT_PREFIX);
            const bool prefixed =
                s.chanarg.compare(0, plen, TH_EFFECT_PREFIX) == 0;

            error(p.line, prefixed
                  ? "instrument '" + p.instrument + "' has effect '" +
                    inst->effect + "', which declares no chanarg called '" +
                    s.chanarg.substr(plen) + "'"
                  : "instrument '" + p.instrument + "' is '" +
                    inst->dsp + "', which declares no chanarg called '" +
                    s.chanarg + "'");
            continue;
        }

        /* Two things driving one knob, and one of them is a human hand.
         *
         * A knob binding is a push and so is a chanarg sink, so both
         * writing the same arg is last-writer-wins -- which in practice
         * means the walk wins, every time it fires, and the slider
         * appears to do nothing a second after you let go of it. There
         * is no reading of the file where that was the intention, and it
         * is invisible from either end. If what was wanted is a starting
         * point the walk moves away from, that is a plain number. */
        for (size_t k = 0; k < inst->args.size(); k++)
            if (inst->args[k].name == s.chanarg &&
                !inst->args[k].knob.empty())
                error(p.line, "'" + s.chanarg + "' on instrument '" +
                      p.instrument + "' is already driven by '@" +
                      inst->args[k].knob + "'; a sink and a knob would "
                      "fight over it (write a plain number for a "
                      "starting point)");
    }
}

bool
thcGenLoader::parseStatement (thcScheduler *sched)
{
    const Token &t = peek();

    if (t.kind == Token::KNOB)
        return parseKnobStatement(sched);

    if (t.kind != Token::WORD)
    {
        error(t.line, "expected a statement, got '" + t.text + "'");
        return false;
    }

    /* The four info statements. Contextual keywords, unlike .dsp's -- the
       lexer hands every identifier over as a WORD and this decides which
       words it has opinions about -- so `category' reserves nothing: a chain,
       a knob or an instrument may still be called that. */
    if (t.text == "name" || t.text == "author" || t.text == "description" ||
        t.text == "category")
    {
        Token key = take();
        const Token &v = peek();

        if (v.kind != Token::STRING)
        {
            error(v.line, key.text + " wants a quoted string");
            return false;
        }

        Token s = take();

        if (key.text == "name")
            name_ = s.text;
        else if (key.text == "author")
            author_ = s.text;
        else if (key.text == "category")
            category_ = s.text;
        else
            description_ = s.text;

        return expectPunct(';');
    }

    if (t.text == "tempo" || t.text == "seed")
    {
        Token key = take();
        const Token &v = peek();

        if (v.kind != Token::NUMBER)
        {
            error(v.line, key.text + " wants a number");
            return false;
        }

        Token n = take();

        if (key.text == "tempo")
        {
            /* Said here; setTempo would only ignore it. */
            if (!(n.num > 0 && n.num <= thcScheduler::MAX_TEMPO_BPM))
            {
                error(n.line, "tempo must be above 0 and at most " +
                      std::to_string((int)thcScheduler::MAX_TEMPO_BPM));
                return false;
            }

            sched->setTempo(n.num);
        }
        else
        {
            /* Stage seeds derive from the master seed at addStage time,
               so a seed arriving after any chain exists could not mean
               what it says. The writer's rules put it at the top; a
               hand-written file that does not gets told, not humored. */
            if (sched->chainCount() > 0)
            {
                error(n.line, "seed must come before the first chain");
                return false;
            }

            /* The whole point of a pinned seed is that this exact
               number replays this exact piece; -3 or 19.5 silently
               folded through an unsigned cast would replay something,
               just not what the file says. */
            if (n.num < 0 || n.num > 4294967295.0 ||
                n.num != std::floor(n.num))
            {
                error(n.line, "seed is a whole number, 0 to 4294967295");
                return false;
            }

            hasSeed_ = true;
            seed_ = (unsigned)n.num;
            sched->setMasterSeed(seed_);
        }

        return expectPunct(';');
    }

    if (t.text == "rhythm")
    {
        take();
        return parseRhythm();
    }

    if (t.text == "motif")
    {
        take();
        return parseMotif();
    }

    if (t.text == "figure")
    {
        take();
        return parseFigure();
    }

    if (t.text == "phrase")
    {
        take();
        return parsePhrase();
    }

    if (t.text == "scale")
    {
        take();
        return parseScale();
    }

    if (t.text == "preset")
    {
        take();
        return parsePreset();
    }

    if (t.text == "tuning")
    {
        take();
        return parseTuning();
    }

    if (t.text == "meter")
    {
        take();
        return parseMeter();
    }

    if (t.text == "section")
    {
        take();
        return parseSection(sched);
    }

    if (t.text == "cue")
    {
        take();
        return parseCue(sched);
    }

    if (t.text == "instrument")
    {
        take();

        /* Declared, if not loadable: a sink naming it has nothing to add
           to the error the declaration already made. */
        const std::string name = peek().kind == Token::WORD ? peek().text
                                                             : "";

        if (parseInstrument(sched))
            return true;

        failedInstruments_.insert(name);
        return false;
    }

    if (t.text == "effect")
    {
        Token key = take();

        return parseMasterEffect(sched, key);
    }

    if (t.text == "chain")
    {
        take();
        return parseChain(sched);
    }

    error(t.line, "unknown statement '" + t.text + "'");
    return false;
}

/* @density = 0.85;  and  @density.min = 0;  -- the same spellings the
 * .dsp parser gives a chanarg, applied to a piece knob (which IS a
 * thArg, so the metadata means what it already means everywhere). */
bool
thcGenLoader::parseKnobStatement (thcScheduler *sched)
{
    Token knobTok = take();          /* the @name */
    const std::string &kname = knobTok.text;

    if (peek().kind == Token::PUNCT && peek().text[0] == '=')
    {
        take();

        const Token &v = peek();

        if (v.kind != Token::NUMBER)
        {
            error(v.line, "@" + kname + " wants a number");
            return false;
        }

        Token n = take();

        sched->addKnob(kname, (float)n.num);

        return expectPunct(';');
    }

    if (peek().kind == Token::PUNCT && peek().text[0] == '.')
    {
        take();

        const Token &m = peek();

        if (m.kind != Token::WORD)
        {
            error(m.line, "expected a metadata name after '@" + kname + ".'");
            return false;
        }

        Token meta = take();

        if (!expectPunct('='))
            return false;

        thArg *knob = sched->knobMeta(kname);

        if (knob == NULL)
        {
            error(meta.line, "'@" + kname + "." + meta.text +
                  "' set before '@" + kname + "' was declared");
            return false;
        }

        const Token &v = peek();

        if (v.kind == Token::NUMBER)
        {
            Token n = take();

            if (meta.text == "min")
                knob->setMin((float)n.num);
            else if (meta.text == "max")
                knob->setMax((float)n.num);
            else if (meta.text == "widget")
            {
                if (n.num != thArg::HIDE && n.num != thArg::SLIDER &&
                    n.num != thArg::CHANARG)
                {
                    error(n.line, "'@" + kname + ".widget' is not a widget");
                    return false;
                }

                knob->setWidgetType((thArg::WidgetType)n.num);
            }
            else if (meta.text == "step")
                knob->setStep((float)n.num, true);
            else
            {
                error(n.line, "unknown numeric knob metadata '" +
                      meta.text + "'");
                return false;
            }
        }
        else if (v.kind == Token::STRING)
        {
            Token s = take();

            if (meta.text == "label")
                knob->setLabel(s.text);
            else if (meta.text == "units")
                knob->setUnits(s.text);
            else if (meta.text == "group")
                knob->setGroup(s.text);
            else if (meta.text == "values")
                knob->setValueNames(s.text, true);
            else
            {
                error(s.line, "unknown string knob metadata '" +
                      meta.text + "'");
                return false;
            }
        }
        else
        {
            error(v.line, "knob metadata wants a number or a string");
            return false;
        }

        return expectPunct(';');
    }

    error(peek().line, "expected '=' or '.' after '@" + kname + "'");
    return false;
}

bool
thcGenLoader::parseScale (void)
{
    const Token &n = peek();

    if (n.kind != Token::WORD)
    {
        error(n.line, "scale wants a name");
        return false;
    }

    Token nameTok = take();
    const Token &v = peek();

    if (phrases_.count(nameTok.text))
    {
        error(nameTok.line, "scale " + nameTok.text + " is a phrase's name");
        return false;
    }

    if (modes_.count(nameTok.text))
    {
        error(nameTok.line, "duplicate degree scale " + nameTok.text);
        return false;
    }

    if (v.kind == Token::WORD && v.text == "degrees")
        return parseDegrees(nameTok);

    if (v.kind != Token::STRING)
    {
        error(v.line, "scale " + nameTok.text + " wants a quoted note list");
        return false;
    }

    Token notes = take();

    std::vector<int> resolved;
    std::string bad;

    if (!thParseNoteList(notes.text, resolved, bad))
    {
        error(notes.line, "scale " + nameTok.text +
              ": bad note name '" + bad + "'");
        return false;
    }

    scales_[nameTok.text] = resolved;

    return expectPunct(';');
}

/* The words a phrase term is read with, which no motif or rhythm may be
   named. */
static bool
isPhraseWord (const std::string &word)
{
    static const char *const words[] = {
        "then", "invert", "retrograde", "shift", "with", "repeat", "stretch",
        NULL };

    for (int i = 0; words[i] != NULL; i++)
        if (word == words[i])
            return true;

    return false;
}

static bool
readDegree (const std::string &word, int &degree)
{
    std::istringstream item(word);
    item.imbue(std::locale::classic());
    return (item >> degree) && item.eof();
}

/* A name as an error or a context quotes it: short, since a few bytes can
   repeat a long one declared elsewhere. */
static std::string
quotedName (const std::string &name)
{
    return "'" + (name.size() > 64 ? name.substr(0, 64) + "..." : name) + "'";
}

static std::string
termContext (const std::string &owner, size_t term)
{
    return owner + " term " + std::to_string(term);
}

/* Term 0 is a whole declaration. The context is spelled out only for an
   error: a sequence of many terms would otherwise copy its owner's name
   once per term. */
bool
thcGenLoader::readDegreePattern (const Token &list, const std::string &owner,
                                 size_t term, DegreePattern &steps, PatternKind kind)
{
    auto context = [&] { return term ? termContext(owner, term) : owner; };
    std::istringstream words(list.text);
    std::string word;

    while (words >> word)
    {
        if (kind != PatternKind::Pitches && word == ".")
        {
            ++steps.slots;
            continue;
        }

        if (kind != PatternKind::Pitches && word == "_")
        {
            if (steps.notes.empty() ||
                steps.notes.back().start + steps.notes.back().length !=
                steps.slots)
            {
                error(list.line, context() + " slot " +
                      std::to_string(steps.slots + 1) + ": tie needs a "
                      "preceding note in this term; use '.' for silence");
                return false;
            }

            ++steps.notes.back().length;
            ++steps.slots;
            continue;
        }

        int degree = 0;
        if (kind == PatternKind::Rhythm && word != "x" && word != "X")
        {
            error(list.line, context() + " slot " +
                  std::to_string(steps.slots + 1) + ": expected x, X, _ or .");
            return false;
        }
        if (kind != PatternKind::Rhythm && !readDegree(word, degree))
        {
            error(list.line, kind == PatternKind::Pitches ?
                  context() + ": expected a signed degree, got '" + word + "'" :
                  "invalid phrase degree '" + word + "'");
            return false;
        }

        steps.notes.push_back({degree, steps.slots++, 1, word == "X"});
    }

    if (kind != PatternKind::Pitches && steps.slots == 0)
    {
        error(list.line, kind == PatternKind::Rhythm ?
                  context() + " needs at least one slot" :
                  "expected at least one degree or rest");
        return false;
    }

    return true;
}

bool
thcGenLoader::parseRhythm (void)
{
    const Token name = take();
    if (name.kind == Token::WORD && isPhraseWord(name.text))
    {
        error(name.line, "rhythm cannot be named '" + name.text +
              "', a word a phrase is read with");
        return false;
    }
    if (name.kind != Token::WORD || rhythms_.count(name.text) || figures_.count(name.text))
    {
        error(name.line, "rhythm wants a fresh rhythm name");
        return false;
    }
    DegreePattern pattern;
    Pattern group;
    const std::string owner = "rhythm " + quotedName(name.text);
    if (peek().kind == Token::PUNCT && peek().text == "(")
    {
        group = readForm({}, owner, SequenceKind::Rhythm);
        if (!group)
            return false;
    }
    else if (peek().kind == Token::WORD && peek().text == "euclid")
    {
        take();
        auto readCount = [&](unsigned &count) {
            const Token value = take();
            const char *end = value.text.data() + value.text.size();
            const auto parsed = std::from_chars(value.text.data(), end, count);
            if (value.kind == Token::NUMBER && parsed.ec == std::errc() && parsed.ptr == end)
                return true;
            error(value.line, owner + ": euclid wants literal nonnegative integer counts");
            return false;
        };
        unsigned fills, slots;
        if (!readCount(fills))
            return false;
        const Token separator = take();
        if (separator.kind != Token::WORD || separator.text != "of")
        {
            error(separator.line, owner + ": expected 'of' between euclid counts");
            return false;
        }
        if (!readCount(slots))
            return false;
        if (slots < 1 || slots > 64 || fills > slots)
        {
            error(name.line, owner + ": euclid needs 1 to 64 slots and at most "
                  "one attack per slot");
            return false;
        }
        pattern.slots = slots;
        for (unsigned step = 0; step < slots; ++step)
            if (thcEuclidOnsetAt(step, slots, fills, 0))
                pattern.notes.push_back({0, step, 1, false});
    }
    else
    {
        const Token list = take();
        if (list.kind != Token::STRING)
        {
            error(list.line, "rhythm wants a quoted list of slots, a "
                  "parenthesized group or euclid F of S");
            return false;
        }
        if (!readDegreePattern(list, owner, 0, pattern, PatternKind::Rhythm))
            return false;
    }
    if (!expectPunct(';'))
        return false;
    rhythms_.emplace(name.text, group ? group :
                     std::make_shared<const DegreePattern>(std::move(pattern)));
    return true;
}

/* `motif rise "0 2 4 7 . 4 2 -1";'
 *
 * A phrase's degrees and rests with no mode or anchor yet, so that
 * phrases in different modes and from different anchors can share them.
 * Each phrase that names it checks its degrees against its own keyboard.
 */
bool
thcGenLoader::parseMotif (void)
{
    const Token name = take();

    if (name.kind == Token::WORD && isPhraseWord(name.text))
    {
        error(name.line, "motif cannot be named '" + name.text +
              "', a word a phrase is read with");
        return false;
    }

    if (name.kind != Token::WORD || motifs_.count(name.text) || figures_.count(name.text))
    {
        error(name.line, "motif wants a fresh motif name");
        return false;
    }

    DegreePattern steps;
    Pattern group;
    const std::string owner = "motif " + quotedName(name.text);
    if (peek().kind == Token::PUNCT && peek().text == "(")
    {
        group = readForm(ANY_DEGREE, owner, SequenceKind::Motif);
        if (!group)
            return false;
    }
    else
    {
        const Token list = take();
        if (list.kind != Token::STRING)
        {
            error(list.line, "motif wants a quoted list of degrees or a parenthesized group");
            return false;
        }
        if (!readDegreePattern(list, owner, 1, steps))
            return false;
    }
    if (!expectPunct(';'))
        return false;

    motifs_.emplace(name.text, group ? group :
                    std::make_shared<const DegreePattern>(std::move(steps)));

    return true;
}

const thcGenLoader::ResolvedPhrase *
thcGenLoader::resolvedPhrase (const std::string &name) const
{
    auto it = phrases_.find(name);
    return it == phrases_.end() ? nullptr : &it->second;
}

/* `phrase theme in major19 from C4 "0 2 4 7 . 4 2 -1";'
 *
 * A melody counted in a degree scale's members: 0 is the anchor, which
 * has to be one, 1 the next member up, -1 the one below, a `.' a rest
 * and a `_' one more slot of the attack before it, written in quotes or
 * as a motif's name. It resolves here, once, to spans of keys over
 * slots. One without ties is a note list in scales_ as well, the keys
 * and rests a quoted list would give, so a stage given one by name never
 * knows it was a phrase; all it carries past this point is its mode's
 * tuning, which a chain that plays it is held to as it is by a mode.
 */
bool
thcGenLoader::parsePhrase (void)
{
    const Token name = take();

    if (name.kind != Token::WORD || scales_.count(name.text) ||
        phrases_.count(name.text) || modes_.count(name.text))
    {
        error(name.line, "phrase wants a fresh name");
        return false;
    }

    const Token in = take();
    const Token ref = take();
    auto mode = modes_.find(ref.text);
    auto scale = phrases_.count(ref.text) ? scales_.end() : scales_.find(ref.text);

    if (in.kind != Token::WORD || in.text != "in" ||
        ref.kind != Token::WORD || (mode == modes_.end() && scale == scales_.end()))
    {
        error(ref.line, "phrase wants 'in' and a declared scale");
        return false;
    }

    const Token from = take();
    const Token anchor = take();
    std::vector<int> members;
    std::vector<int> note;
    std::string bad;

    if (mode != modes_.end())
        members = mode->second.members;
    else
    {
        /* In every octave, as xform::quantize reads a plain scale. */
        bool inScale[12] = {};

        for (int key : scale->second)
            if (key >= 0)
                inScale[key % 12] = true;
        for (int key = 0; key < 128; key++)
            if (inScale[key % 12])
                members.push_back(key);
    }

    if (from.kind != Token::WORD || from.text != "from" ||
        (anchor.kind != Token::WORD && anchor.kind != Token::STRING) ||
        !thParseNoteList(anchor.text, note, bad) || note.size() != 1 ||
        !std::binary_search(members.begin(), members.end(), note[0]))
    {
        error(anchor.line, "phrase wants 'from' and an anchor, one note "
              "in " + ref.text);
        return false;
    }

    const int origin = (int)(std::lower_bound(members.begin(),
                                              members.end(), note[0]) -
                             members.begin());
    ResolvedPhrase phrase;

    if (mode != modes_.end())
        phrase.tuning = mode->second.tuning;

    const DegreeRange limits{-origin, (int)members.size() - origin - 1};
    const std::string owner = "phrase " + quotedName(name.text);
    const auto pattern = readForm(limits, owner, SequenceKind::Phrase);
    if (!pattern)
        return false;

    if (!expectPunct(';'))
        return false;

    phrase.slots = pattern->slots;
    phrase.notes.reserve(pattern->notes.size());
    for (const auto &note : pattern->notes)
    {
        phrase.notes.push_back({members[origin + note.degree], note.start,
                                note.length, note.accented});
        if (note.length > 1)
            phrase.hasTies = true;
    }

    if (!phrase.hasTies)
    {
        if (!hold(phrase.slots, owner, name.line))
            return false;

        std::vector<int> keys(phrase.slots, -1);

        for (const auto &note : phrase.notes)
            keys[note.start] = note.key;

        scales_[name.text] = std::move(keys);
    }

    phrases_.emplace(name.text, std::move(phrase));

    return true;
}

static const size_t MAX_PHRASE_SLOTS = (size_t)1 << 20;

/* A declaration can name a pattern a million notes long in a few bytes,
   so what one file may copy and keep is limited as well as each pattern. */
static const size_t MAX_FORM_WORK = 64 * MAX_PHRASE_SLOTS;
static const size_t MAX_HELD = 16 * MAX_PHRASE_SLOTS;
static const size_t MAX_GROUP_DEPTH = 64;

/* Asked before the work it pays for. */
bool
thcGenLoader::spend (const Form &form, size_t cost)
{
    if (cost > MAX_FORM_WORK - formWork_)
    {
        error(form.line, form.owner + ": the file's motifs, rhythms and phrases take more than " +
              std::to_string(MAX_FORM_WORK) + " steps to build");
        return false;
    }
    formWork_ += cost;
    return true;
}

/* A form's pattern is built before it is asked for here, as its size is not
   known until then; the slot limit bounds that one. */
bool
thcGenLoader::hold (size_t count, const std::string &owner, int line)
{
    if (count > MAX_HELD - held_)
    {
        error(line, owner + ": the file's motifs, rhythms and phrases hold more than " +
              std::to_string(MAX_HELD) + " notes and slots");
        return false;
    }
    held_ += count;
    return true;
}

/* The atom that is all a form is, or null where it changes or joins any. */
const thcGenLoader::FormNode *
thcGenLoader::onlyAtom (const Form &form)
{
    const FormNode *node = &form.nodes[0];
    for (;;)
    {
        switch (node->op)
        {
        case FormNode::Op::Seq:
            if (node->parts.size() != 1)
                return nullptr;
            node = &form.nodes[node->parts[0]];
            break;
        case FormNode::Op::Repeat:
        case FormNode::Op::Stretch:
            if (node->count != 1)
                return nullptr;
            node = &form.nodes[node->operand];
            break;
        case FormNode::Op::Transform:
            if (node->invert || node->retrograde || node->rhythm ||
                node->firstShift != node->endShift)
                return nullptr;
            node = &form.nodes[node->operand];
            break;
        case FormNode::Op::Ref:
        case FormNode::Op::Param:
        case FormNode::Op::Call:
            return node;
        }
    }
}

/* Parsed whole, then played. A parse error stands only if what was parsed
   before it plays, so the error reported is the first in the text: a term
   that cannot play is reported ahead of a syntax error after it. Null on an
   error. */
thcGenLoader::Pattern
thcGenLoader::readForm (DegreeRange limits, const std::string &owner, SequenceKind kind)
{
    Form form;
    form.owner = owner;
    form.line = peek().line;
    const size_t before = errors_.size();
    const bool parsed = parseForm(form, kind);
    // Another name for a declared pattern shares it. A phrase still has to
    // check it against its keyboard, and a quoted list may be longer than a
    // group may.
    const FormNode *atom = parsed && kind != SequenceKind::Phrase ? onlyAtom(form) : nullptr;
    if (atom && atom->op == FormNode::Op::Ref && !atom->quoted &&
        atom->ref->slots <= MAX_PHRASE_SLOTS)
        return atom->ref;
    const std::vector<std::string> parseErrors(errors_.begin() + before, errors_.end());
    errors_.resize(before);
    auto pattern = std::make_shared<DegreePattern>();
    if (playForm(form, limits, {}, *pattern) && parsed)
        return hold(pattern->notes.size(), owner, form.line) ? pattern : nullptr;
    if (errors_.size() == before)
        errors_.insert(errors_.end(), parseErrors.begin(), parseErrors.end());
    return nullptr;
}

/* Groups still open are kept on a stack, so nesting does not recurse. */
bool
thcGenLoader::parseForm (Form &form, SequenceKind kind)
{
    struct Open { size_t node; int line; };
    std::vector<Open> groups;
    for (size_t term = 1; ; ++term)
    {
        while (peek().kind == Token::PUNCT && peek().text == "(")
        {
            if (groups.size() == MAX_GROUP_DEPTH)
            {
                error(peek().line, termContext(form.owner, term) + ": groups nest more than " +
                      std::to_string(MAX_GROUP_DEPTH) + " deep");
                return false;
            }
            form.nodes[groups.empty() ? 0 : groups.back().node].parts.push_back(form.nodes.size());
            groups.push_back({form.nodes.size(), take().line});
            form.nodes.emplace_back();
        }
        if (!groups.empty() && peek().kind == Token::PUNCT && peek().text == ")")
        {
            error(peek().line, termContext(form.owner, term) + ": expected a " +
                  (kind == SequenceKind::Rhythm ? "rhythm" : "phrase") + " term before ')'");
            return false;
        }
        size_t parent = groups.empty() ? 0 : groups.back().node;
        if (!parseFormTerm(form, parent, term, kind))
            return false;

        size_t item = form.nodes[parent].parts.back();
        for (;;)
        {
            if (peek().kind == Token::WORD &&
                (peek().text == "repeat" || peek().text == "stretch"))
            {
                const Token op = take();
                const Token count = take();
                const char *last = count.text.data() + count.text.size();
                size_t factor = 0;
                const auto parsed = std::from_chars(count.text.data(), last, factor);
                if (count.kind != Token::NUMBER || parsed.ec != std::errc() ||
                    parsed.ptr != last || factor == 0)
                {
                    error(count.line, termContext(form.owner, term) + ": " + op.text +
                          " wants a positive integer count");
                    return false;
                }
                FormNode scale;
                scale.op = op.text == "repeat" ? FormNode::Op::Repeat : FormNode::Op::Stretch;
                scale.line = count.line;
                scale.term = term;
                scale.count = factor;
                scale.operand = item;
                item = form.nodes.size();
                form.nodes[parent].parts.back() = item;
                form.nodes.push_back(std::move(scale));
            }
            if (peek().kind != Token::PUNCT || peek().text != ")")
                break;
            if (groups.empty())
            {
                if (kind == SequenceKind::Argument)
                    return true;
                error(peek().line, termContext(form.owner, term) + ": unexpected ')'");
                return false;
            }
            take();
            item = groups.back().node;
            groups.pop_back();
            parent = groups.empty() ? 0 : groups.back().node;
        }
        if ((kind == SequenceKind::Motif || kind == SequenceKind::Rhythm) && groups.empty())
            return true;
        if (peek().kind != Token::WORD || peek().text != "then")
            break;
        take();
    }
    if (!groups.empty())
    {
        error(groups.back().line, form.owner + ": expected ')' to close group");
        return false;
    }
    return true;
}

/* One term: a rhythm's quoted slots or name, or a phrase term -- a quoted
 * list, a motif's name or a figure's call, perhaps fitted `with' a rhythm, after any of
 * `invert', which turns each degree's sign over, `retrograde', which reads
 * the term last to first, and `shift N', which moves this term's anchor N
 * members. An invert or a retrograde given twice cancels.
 */
bool
thcGenLoader::parseFormTerm (Form &form, size_t parent, size_t term, SequenceKind kind)
{
    size_t token = pos_;
    Token list = take();
    FormNode atom;
    atom.line = list.line;
    atom.term = term;
    auto readLiteral = [&](PatternKind kind) {
        auto pattern = std::make_shared<DegreePattern>();
        atom.op = FormNode::Op::Ref;
        atom.ref = pattern;
        atom.quoted = true;
        return readDegreePattern(list, form.owner, term, *pattern, kind);
    };
    auto attach = [&](FormNode &node) {
        form.nodes[parent].parts.push_back(form.nodes.size());
        form.nodes.push_back(std::move(node));
    };
    if (kind == SequenceKind::Rhythm)
    {
        if (list.kind == Token::STRING)
        {
            if (!readLiteral(PatternKind::Rhythm))
                return false;
        }
        else
        {
            auto found = rhythms_.find(list.text);
            if (list.kind != Token::WORD || found == rhythms_.end())
            {
                error(list.line, termContext(form.owner, term) +
                      ": expected a declared rhythm or quoted slots");
                return false;
            }
            atom.op = FormNode::Op::Ref;
            atom.ref = found->second;
        }
        attach(atom);
        return true;
    }

    // Attached even when the term fails, as its shifts read so far must still play.
    FormNode transform;
    transform.op = FormNode::Op::Transform;
    transform.term = term;
    transform.firstShift = form.shifts.size();
    auto fail = [&]() {
        transform.endShift = form.shifts.size();
        attach(transform);
        return false;
    };
    for (;; token = pos_, list = take())
    {
        if (list.kind != Token::WORD)
            break;

        if (list.text == "invert")
            transform.invert = !transform.invert;
        else if (list.text == "retrograde")
            transform.retrograde = !transform.retrograde;
        else if (list.text == "shift")
        {
            const bool sign = peek().kind == Token::PUNCT &&
                              (peek().text == "+" || peek().text == "-");
            const std::string prefix = sign ? take().text : "";
            const Token number = take();
            std::istringstream input(prefix + number.text);
            int count;

            input.imbue(std::locale::classic());

            if (number.kind != Token::NUMBER || !(input >> count) ||
                !input.eof())
            {
                error(number.line, "shift wants a signed integer degree "
                      "count");
                return fail();
            }
            const long long anchor = form.shifts.size() == transform.firstShift ? 0 :
                                     form.shifts.back().anchor;
            form.shifts.push_back({anchor + count, number.line});
        }
        else
            break;
    }
    atom.line = list.line;

    const bool call = list.kind == Token::WORD && peek().kind == Token::PUNCT &&
                      peek().text == "(" && !motifs_.count(list.text) && !isPhraseWord(list.text);
    if (call && !parseCall(form, list, atom))
        return fail();

    const bool withRhythm = peek().kind == Token::WORD &&
                            peek().text == "with";
    if (list.kind == Token::STRING)
    {
        if (!readLiteral(withRhythm ? PatternKind::Pitches : PatternKind::Motif))
            return fail();
    }
    else if (!call)
    {
        auto motif = motifs_.find(list.text);
        if (list.kind == Token::WORD && params_ && params_->count(list.text))
        {
            atom.op = FormNode::Op::Param;
            atom.param = params_->at(list.text);
        }
        else if (list.kind == Token::WORD && motif != motifs_.end())
        {
            atom.op = FormNode::Op::Ref;
            atom.ref = motif->second;
        }
        else
        {
            error(list.line, list.kind == Token::WORD && figures_.count(list.text) ?
                  "figure " + quotedName(list.text) + " wants its motifs, in parentheses" :
                  "phrase wants a quoted list of degrees or a declared motif");
            return fail();
        }
    }

    if (withRhythm)
    {
        take(); // with
        const bool reverseRhythm = peek().kind == Token::WORD && peek().text == "retrograde";
        if (reverseRhythm)
            take();
        const size_t rhythmToken = pos_;
        const Token name = take();
        auto rhythm = rhythms_.find(name.text);
        if (name.kind != Token::WORD || rhythm == rhythms_.end())
        {
            error(name.line, termContext(form.owner, term) + " wants a declared rhythm after " +
                  (reverseRhythm ? "'with retrograde'" : "'with'"));
            return fail();
        }
        transform.rhythm = rhythm->second;
        transform.retrogradeRhythm = reverseRhythm;
        transform.motifToken = token;
        transform.rhythmToken = rhythmToken;
    }
    transform.operand = form.nodes.size();
    transform.endShift = form.shifts.size();
    form.nodes.push_back(std::move(atom));
    attach(transform);
    return true;
}

/* `changes(broken, "0 2" then rise)': after a figure's name, a sequence for
   each of its parameters. */
bool
thcGenLoader::parseCall (const Form &form, const Token &name, FormNode &call)
{
    take(); // (
    auto figure = figures_.find(name.text);
    if (figure == figures_.end())
    {
        error(name.line, "no figure called " + quotedName(name.text) + " has been declared");
        return false;
    }
    if (parseDepth_ == MAX_GROUP_DEPTH)
    {
        error(name.line, form.owner + ": calls nest more than " +
              std::to_string(MAX_GROUP_DEPTH) + " deep");
        return false;
    }
    call.op = FormNode::Op::Call;
    call.figure = &figure->second;
    for (;;)
    {
        auto arg = std::make_shared<Form>();
        arg->owner = figure->second.body.owner + " argument " +
                     std::to_string(call.args.size() + 1);
        arg->line = name.line;
        ++parseDepth_;
        const bool parsed = parseForm(*arg, SequenceKind::Argument);
        --parseDepth_;
        if (!parsed)
            return false;
        arg->atom = onlyAtom(*arg);
        call.args.push_back(std::move(arg));
        const Token next = take();
        if (next.kind == Token::PUNCT && next.text == ")")
            break;
        if (next.kind != Token::PUNCT || next.text != ",")
        {
            error(next.line, figure->second.body.owner +
                  ": expected ',' or ')' after an argument");
            return false;
        }
    }
    const size_t wanted = figure->second.params.size();
    if (call.args.size() != wanted)
    {
        error(name.line, figure->second.body.owner + " wants " + std::to_string(wanted) +
              (wanted == 1 ? " motif" : " motifs") + "; given " +
              std::to_string(call.args.size()));
        return false;
    }
    return true;
}

bool
thcGenLoader::freshPatternName (const Token &name) const
{
    return name.kind == Token::WORD && !isPhraseWord(name.text) && !motifs_.count(name.text) &&
           !rhythms_.count(name.text) && !figures_.count(name.text);
}

/* `figure answer (motif call) = call then retrograde call;'
 *
 * A sequence with motifs left open, which each call gives. It is read once,
 * here, and its terms that name no parameter and make no call are tried, so
 * that a mistake in those is found though nothing calls it. The rest is
 * checked at each call.
 */
bool
thcGenLoader::parseFigure (void)
{
    const Token name = take();
    if (!freshPatternName(name))
    {
        error(name.line, "figure wants a name no motif, rhythm or figure has");
        return false;
    }
    const std::string owner = "figure " + quotedName(name.text);
    Figure figure;
    if (!expectPunct('('))
        return false;
    for (;;)
    {
        const Token kind = take();
        const Token param = take();
        if (kind.kind != Token::WORD || kind.text != "motif" || !freshPatternName(param) ||
            param.text == name.text ||
            !figure.params.emplace(param.text, figure.params.size()).second)
        {
            error(param.line, owner + ": a parameter is 'motif' and a name nothing else has");
            return false;
        }
        if (peek().kind != Token::PUNCT || peek().text != ",")
            break;
        take();
    }
    if (!expectPunct(')') || !expectPunct('='))
        return false;

    figure.body.owner = owner;
    figure.body.line = name.line;
    params_ = &figure.params;
    const bool parsed = parseForm(figure.body, SequenceKind::Figure);
    params_ = nullptr;
    if (!parsed || !expectPunct(';'))
        return false;
    figure.body.atom = onlyAtom(figure.body);
    for (const FormNode &node : figure.body.nodes)
    {
        DegreePattern alone;
        if (node.op == FormNode::Op::Transform &&
            figure.body.nodes[node.operand].op == FormNode::Op::Ref &&
            !playFormTerm(figure.body, node, ANY_DEGREE, {}, alone))
            return false;
    }
    figures_.emplace(name.text, std::move(figure));
    return true;
}

/* Where a term is, through the calls it is played in. */
std::string
thcGenLoader::playContext (const Form &form, size_t term) const
{
    std::string context;
    for (const Call &call : calls_)
        context += termContext(call.from->owner, call.term) + ", in ";
    return context + termContext(form.owner, term);
}

/* `building' is how many notes wait on this one, held while a call is played
   so that calls inside calls cannot keep more than a file may. */
thcGenLoader::Pattern
thcGenLoader::playAtom (const Form &form, const FormNode &atom, const std::vector<Pattern> &args,
                        size_t building)
{
    if (atom.op == FormNode::Op::Ref)
        return atom.ref;
    if (atom.op == FormNode::Op::Param)
        return args[atom.param];

    if (calls_.size() == MAX_GROUP_DEPTH)
    {
        error(atom.line, playContext(form, atom.term) + ": calls nest more than " +
              std::to_string(MAX_GROUP_DEPTH) + " deep");
        return nullptr;
    }
    const size_t before = held_;
    Pattern result;
    calls_.push_back({&form, atom.term});
    if (hold(building, form.owner, form.line))
        result = playCall(form, atom, args);
    calls_.pop_back();
    held_ = before;
    return result;
}

thcGenLoader::Pattern
thcGenLoader::playCall (const Form &form, const FormNode &call, const std::vector<Pattern> &args)
{
    if (!spend(form, 1 + call.args.size()))
        return nullptr;
    formSteps_ += 1 + call.args.size();
    std::vector<Pattern> given;
    for (const auto &arg : call.args)
    {
        given.push_back(playMotif(*arg, args));
        // One shared with a declaration or a caller is counted there.
        if (!given.back() || (given.back().use_count() == 1 &&
                              !hold(given.back()->notes.size(), form.owner, form.line)))
            return nullptr;
    }
    return playMotif(call.figure->body, given);
}

thcGenLoader::Pattern
thcGenLoader::playMotif (const Form &form, const std::vector<Pattern> &args)
{
    if (form.atom)
        return playAtom(form, *form.atom, args, 0);
    auto pattern = std::make_shared<DegreePattern>();
    return playForm(form, ANY_DEGREE, args, *pattern) ? pattern : nullptr;
}

/* Bind pitches to attacks in a copy. The declaration may serve another term. */
bool
thcGenLoader::fitRhythm (const Form &form, const FormNode &term, const DegreePattern &pitches,
                         DegreePattern &steps)
{
    const FormNode &motif = form.nodes[term.operand];
    // A rest or a tie takes a slot with no attack of its own.
    if (pitches.slots != pitches.notes.size())
    {
        error(motif.line, playContext(form, term.term) + ": motif " +
              quotedName(tokens_[term.motifToken].text) +
              " already contains rests or ties; 'with' needs degrees only");
        return false;
    }
    if (pitches.notes.size() != term.rhythm->notes.size())
    {
        const size_t attacks = term.rhythm->notes.size();
        const size_t degrees = pitches.notes.size();
        error(motif.line, playContext(form, term.term) + ": rhythm " +
              quotedName(tokens_[term.rhythmToken].text) + " has " +
              std::to_string(attacks) + (attacks == 1 ? " attack" : " attacks") +
              "; given " + std::to_string(degrees) +
              (degrees == 1 ? " degree" : " degrees"));
        return false;
    }
    if (!spend(form, term.rhythm->notes.size()))
        return false;
    steps = *term.rhythm;
    formSteps_ += steps.notes.size();
    steps.anchors = pitches.anchors;
    if (term.retrogradeRhythm)
    {
        std::reverse(steps.notes.begin(), steps.notes.end());
        for (auto &note : steps.notes)
            note.start = steps.slots - note.start - note.length;
    }
    for (size_t i = 0; i < steps.notes.size(); ++i)
        steps.notes[i].degree = pitches.notes[i].degree;
    return true;
}

/* In source order, appending to `pattern', with groups on a stack of
   their own. A repeat or stretch acts on the range its operand added. */
bool
thcGenLoader::playForm (const Form &form, DegreeRange limits, const std::vector<Pattern> &args,
                        DegreePattern &pattern)
{
    struct Frame { size_t node, next, slot, note; };
    std::vector<Frame> stack{{0, 0, pattern.slots, pattern.notes.size()}};
    while (!stack.empty())
    {
        const Frame top = stack.back();
        const FormNode &node = form.nodes[top.node];
        const bool scale = node.op == FormNode::Op::Repeat || node.op == FormNode::Op::Stretch;
        if (top.next < (scale ? 1 : node.parts.size()))
        {
            ++stack.back().next;
            stack.push_back({scale ? node.operand : node.parts[top.next], 0,
                             pattern.slots, pattern.notes.size()});
            continue;
        }
        stack.pop_back();
        if (!spend(form, 1))
            return false;
        ++formSteps_;
        switch (node.op)
        {
        case FormNode::Op::Seq:
            break;
        case FormNode::Op::Transform:
            if (!playFormTerm(form, node, limits, args, pattern))
                return false;
            break;
        case FormNode::Op::Repeat:
        case FormNode::Op::Stretch:
        {
            const size_t start = top.slot, first = top.note;
            const size_t factor = node.count;
            const size_t slots = pattern.slots - start;
            if (slots > (MAX_PHRASE_SLOTS - start) / factor)
            {
                error(node.line, playContext(form, node.term) +
                      " makes the phrase longer than " +
                      std::to_string(MAX_PHRASE_SLOTS) + " slots");
                return false;
            }
            // Nested ones would each rescan the whole range for nothing.
            if (factor == 1)
                break;
            const size_t end = pattern.notes.size();
            // Notes are never more than slots, so this cannot overflow.
            if (!spend(form, (end - first) *
                             (node.op == FormNode::Op::Stretch ? 1 : factor - 1)))
                return false;
            if (node.op == FormNode::Op::Stretch)
            {
                for (size_t i = first; i < end; ++i)
                {
                    DegreeSpan &note = pattern.notes[i];
                    note.start = start + (note.start - start) * factor;
                    note.length *= factor;
                    ++formSteps_;
                }
            }
            else if (end > first)
            {
                for (size_t copy = 1; copy < factor; ++copy)
                {
                    for (size_t i = first; i < end; ++i)
                    {
                        DegreeSpan note = pattern.notes[i];
                        note.start += copy * slots;
                        pattern.notes.push_back(note);
                        ++formSteps_;
                    }
                }
            }
            pattern.slots = start + factor * slots;
            break;
        }
        case FormNode::Op::Param:
        case FormNode::Op::Call:
            break; // Only ever a transform's operand.
        case FormNode::Op::Ref:
        {
            const DegreePattern &source = *node.ref;
            if (source.slots > MAX_PHRASE_SLOTS - pattern.slots)
            {
                error(node.line, playContext(form, node.term) + " exceeds " +
                      std::to_string(MAX_PHRASE_SLOTS) + " slots");
                return false;
            }
            if (!spend(form, source.notes.size()))
                return false;
            for (auto note : source.notes)
            {
                note.start += pattern.slots;
                pattern.notes.push_back(note);
                ++formSteps_;
            }
            pattern.slots += source.slots;
            break;
        }
        }
    }
    return true;
}

/* One phrase term's spans and slots, added to `phrase'. False with no
   error for a term whose atom was never parsed, once its shifts are
   checked. */
bool
thcGenLoader::playFormTerm (const Form &form, const FormNode &term, DegreeRange limits,
                            const std::vector<Pattern> &args, DegreePattern &phrase)
{
    if (!spend(form, term.endShift - term.firstShift))
        return false;
    formSteps_ += term.endShift - term.firstShift;
    for (size_t i = term.firstShift; i < term.endShift; ++i)
    {
        const Form::Shift &shift = form.shifts[i];
        if (shift.anchor < limits.low || shift.anchor > limits.high)
        {
            error(shift.line, "shift moves the phrase anchor outside "
                  "the keyboard");
            return false;
        }
        phrase.anchors.low = std::min(phrase.anchors.low, (int)shift.anchor);
        phrase.anchors.high = std::max(phrase.anchors.high, (int)shift.anchor);
    }
    if (term.operand == 0)
        return false;

    const long long shift = term.firstShift == term.endShift ? 0 :
                            form.shifts[term.endShift - 1].anchor;
    const FormNode *list = &form.nodes[term.operand];
    const Pattern source = playAtom(form, *list, args, phrase.notes.size());
    if (!source)
        return false;
    const DegreePattern *steps = source.get();
    DegreePattern fitted;
    if (term.rhythm)
    {
        if (!fitRhythm(form, term, *source, fitted))
            return false;
        steps = &fitted;
    }

    /* A tie-free phrase becomes a list of keys allocated whole, and
       size_t is 32 bits in the browser build; a limit far past any tune
       keeps the sum of a term repeated with `then' from wrapping. */
    if (steps->slots > MAX_PHRASE_SLOTS - phrase.slots)
    {
        error(list->line, playContext(form, term.term) + " makes the phrase longer than " +
              std::to_string(MAX_PHRASE_SLOTS) + " slots");
        return false;
    }

    // A nested shift must land on the keyboard even if its term is silent.
    const long long low = shift + (term.invert ? -(long long)steps->anchors.high :
                                                 (long long)steps->anchors.low);
    const long long high = shift + (term.invert ? -(long long)steps->anchors.low :
                                                  (long long)steps->anchors.high);
    if (low < limits.low || high > limits.high)
    {
        error(list->line, "shift moves the phrase anchor outside the keyboard");
        return false;
    }
    phrase.anchors.low = std::min(phrase.anchors.low, (int)low);
    phrase.anchors.high = std::max(phrase.anchors.high, (int)high);

    if (!spend(form, steps->notes.size()))
        return false;

    const size_t first = phrase.notes.size();

    for (const auto &note : steps->notes)
    {
        ++formSteps_;
        /* Widened first, so that turning over the most negative int
           cannot overflow. */
        const long long offset = term.invert ? -(long long)note.degree :
                                               note.degree;

        const long long degree = shift + offset;
        if (degree < limits.low || degree > limits.high)
        {
            error(list->line, "phrase degree " + std::to_string(offset) +
                  " is outside the keyboard");
            return false;
        }

        const size_t start = term.retrograde ?
            steps->slots - note.start - note.length : note.start;

        phrase.notes.push_back({(int)degree,
                                phrase.slots + start, note.length, note.accented});
    }

    if (term.retrograde)
        std::reverse(phrase.notes.begin() + first, phrase.notes.end());

    phrase.slots += steps->slots;
    return true;
}


/* `scale major19 degrees nineteen "0 3 6 8 11 14 17";'
 *
 * A set of a tuning's degrees, by number, for a stage's `mode'. A degree is
 * a key only where the tuning puts one degree on each key, so that is the
 * one tuning taken: every key mapped, in the order of the scale, rising.
 * Anything else -- a keymap that skips or reorders degrees -- has keys a
 * degree number cannot name, and is refused rather than guessed at.
 *
 * What a stage receives is the answer and not the question: the period,
 * then every key's sounding pitch and whether it is in the mode, so that
 * a composer, which has no tuning of its own, never has to build one.
 */
bool
thcGenLoader::parseDegrees (const Token &nameTok)
{
    take();                                     /* `degrees' */

    const Token name = take();
    auto found = tunings_.find(name.text);

    if (name.kind != Token::WORD || found == tunings_.end())
    {
        error(name.line, "degrees wants a previously declared tuning");
        return false;
    }

    if (scales_.count(nameTok.text) || peek().kind != Token::STRING)
    {
        error(name.line, "degrees wants a fresh scale name and a quoted "
              "degree list");
        return false;
    }

    const thTuning &tuning = *found->second;
    thScale scale;
    thKeymap plain;
    std::string err;

    if (!scale.parseValues(tuning.text.scale, name.text, err) ||
        (!tuning.text.keymap.empty() &&
         !plain.parseValues(tuning.text.keymap, err)))
    {
        error(name.line, err);
        return false;
    }

    const int period = (int)scale.cents.size();

    if (period > 128)
    {
        error(name.line, "degree scales take a tuning of at most 128 "
              "degrees to its period");
        return false;
    }

    /* One degree a key is the keymap's own anchors with no map. */
    plain.size = 0;
    plain.map.clear();
    plain.periodDegree = 0;

    thTuning linear;
    bool same = linear.build(scale, plain, err);

    for (int key = 0; same && key < 128; key++)
        same = tuning.mapped(key) &&
               std::fabs(linear.note(key) - tuning.note(key)) < 1e-9 &&
               (key == 0 || tuning.note(key) > tuning.note(key - 1));

    if (!same)
    {
        error(name.line, "degree scales want a tuning with one degree on "
              "every key, rising");
        return false;
    }

    /* A stage compares distances between these pitches, and two equal
       ones must compare equal although each came out of a cents sum a
       rounding apart: thcMode calls distances within 1e-9 semitones a
       tie. Keys under 0.01 cent apart would let a rounding decide, and no
       tuning anyone plays comes near: a 128-EDO step is 9.4 cents, a
       schisma 2. */
    for (int key = 1; key < 128; key++)
    {
        const double gap = 100 * (tuning.note(key) - tuning.note(key - 1));

        /* Less a millionth of a cent, so that keys written exactly at
           the floor are not refused for a rounding of their sum. */
        if (gap < 0.01 - 1e-6)
        {
            std::ostringstream why;

            why << "degree scales want keys at least 0.01 cent apart; keys "
                << key - 1 << " and " << key << " are "
                << std::setprecision(2) << gap << " cent apart";
            error(name.line, why.str());
            return false;
        }
    }

    std::vector<bool> degrees(period);
    std::istringstream list(take().text);
    std::string word;

    while (list >> word)
    {
        std::istringstream item(word);
        int degree;

        if (!(item >> degree) || !item.eof() || degree < 0 ||
            degree >= period || degrees[degree])
        {
            error(name.line, "invalid or duplicate tuning degree '" +
                  word + "'");
            return false;
        }

        degrees[degree] = true;
    }

    std::ostringstream payload;
    std::vector<int> members;

    payload.imbue(std::locale::classic());
    payload << std::setprecision(17) << period;

    for (int key = 0; key < 128; key++)
    {
        const bool in = degrees[((key - plain.middle) % period + period) %
                                period];

        if (in)
            members.push_back(key);

        payload << ' ' << tuning.note(key) << ' ' << in;
    }

    if (members.empty())
    {
        error(name.line, "degree scale has no playable keys");
        return false;
    }

    modes_[nameTok.text] = { name.text, payload.str(), std::move(members) };

    return expectPunct(';');
}

bool
thcGenLoader::parseTuning (void)
{
    const Token &n = peek();

    if (n.kind != Token::WORD)
    {
        error(n.line, "tuning wants a name");
        return false;
    }

    Token nameTok = take();
    const std::string what = "tuning " + nameTok.text;

    if (tunings_.count(nameTok.text) || failedTunings_.count(nameTok.text))
    {
        error(nameTok.line, "tuning '" + nameTok.text + "' is already declared");
        return false;
    }

    failedTunings_.insert(nameTok.text);

    if (!expectPunct('{'))
        return false;

    /* Each a string of what a .scl and a .kbm have one to a line: the
       degrees, and the keymap's seven header values and its map. A .gen
       string is one line with no escapes and a .scl's comments are `!',
       which .gen does not lex, so the files' own text cannot sit here. */
    Token scale, keymap;

    scale.kind = keymap.kind = Token::END;      /* END: not given */

    while (true)
    {
        const Token &t = peek();

        if (t.kind == Token::PUNCT && t.text[0] == '}')
        {
            take();
            break;
        }

        if (t.kind != Token::WORD)
        {
            error(t.line, t.kind == Token::END ? "unterminated " + what
                                               : what + ": expected a field");
            return false;
        }

        Token field = take();

        /* `edo = 19;' is a scale of 19 equal steps to the octave, written
           out as the degrees a `scale' would give, so that from here on
           the tuning is any other tuning and saves as one. */
        if (field.text == "edo")
        {
            if (!expectPunct('='))
                return false;

            const Token div = take();

            if (scale.kind != Token::END || div.kind != Token::NUMBER ||
                !(div.num >= 1 && div.num <= 128 && floor(div.num) == div.num))
            {
                error(field.line, what + ": edo wants a whole number of "
                      "divisions from 1 to 128, and no scale beside it");
                return false;
            }

            std::ostringstream values;

            values.imbue(std::locale::classic());
            values << std::fixed << std::setprecision(14);

            for (int i = 1; i <= (int)div.num; i++)
                values << (i == 1 ? "" : " ") << 1200.0 * i / div.num;

            scale = field;
            scale.kind = Token::STRING;
            scale.text = values.str();

            if (!expectPunct(';'))
                return false;

            continue;
        }

        Token *into = field.text == "scale" ? &scale
                    : field.text == "keymap" ? &keymap : NULL;

        if (into == NULL)
        {
            error(field.line, what + ": no field '" + field.text +
                  "'; it takes scale, edo and keymap");
            return false;
        }

        if (into->kind == Token::STRING)
        {
            error(field.line, what + " sets " + field.text + " twice");
            return false;
        }

        if (!expectPunct('='))
            return false;

        if (peek().kind != Token::STRING)
        {
            error(peek().line, what + ": " + field.text + " wants a quoted list");
            return false;
        }

        *into = take();

        if (!expectPunct(';'))
            return false;
    }

    if (!expectPunct(';'))
        return false;

    if (scale.kind != Token::STRING)
    {
        error(nameTok.line, what + " wants a scale");
        return false;
    }

    thScale s;
    thKeymap m;
    std::string err;

    if (!s.parseValues(scale.text, nameTok.text, err))
    {
        error(scale.line, what + ": scale: " + err);
        return false;
    }

    if (keymap.kind == Token::STRING && !m.parseValues(keymap.text, err))
    {
        error(keymap.line, what + ": keymap: " + err);
        return false;
    }

    auto tuning = std::make_shared<thTuning>();

    if (!tuning->build(s, m, err))
    {
        error(nameTok.line, what + ": " + err);
        return false;
    }

    tuning->text = { nameTok.text, scale.text,
                     keymap.kind == Token::STRING ? keymap.text : "" };
    failedTunings_.erase(nameTok.text);
    tunings_[nameTok.text] = tuning;
    tuningTexts_[nameTok.text] = tuning->text;

    return true;
}

/* `preset warm { res = 0.8; fmin = 0.06; };'
 *
 * A named vector of chanarg values -- a *preset*, and the noun a composer
 * needs before it can move a timbre at all. A patch's declared chanargs
 * are a vector of floats, and a vector of floats is something a morph can
 * interpolate, a GA can breed and a file can save; without a name for
 * one, every composer that wants to move a timbre has to carry the whole
 * vector in its own params.
 *
 * Deliberately plain numbers. A knob inside a preset would make it not a
 * vector but an expression that happens to have a value right now, and
 * the two things a preset is for -- interpolating between them, and
 * saving them -- both want the fixed reading. The knob belongs on the
 * stage that *uses* the preset, where it already works.
 *
 * Declaration order is kept (see Preset in the header): the vector is the
 * point, and the panel that eventually draws one should show it the way
 * its author grouped it.
 */
bool
thcGenLoader::parsePreset (void)
{
    const Token &n = peek();

    if (n.kind != Token::WORD)
    {
        error(n.line, "preset wants a name");
        return false;
    }

    Token nameTok = take();

    if (presets_.find(nameTok.text) != presets_.end())
    {
        error(nameTok.line, "preset '" + nameTok.text +
              "' is already declared");
        return false;
    }

    if (!expectPunct('{'))
        return false;

    Preset vec;

    while (true)
    {
        const Token &t = peek();

        if (t.kind == Token::PUNCT && t.text[0] == '}')
        {
            take();
            break;
        }

        if (t.kind == Token::END)
        {
            error(t.line, "unterminated preset '" + nameTok.text + "'");
            return false;
        }

        if (t.kind != Token::WORD)
        {
            error(t.line, "preset " + nameTok.text +
                  ": expected a chanarg name");
            return false;
        }

        Token arg = take();

        for (size_t i = 0; i < vec.size(); i++)
            if (vec[i].first == arg.text)
            {
                error(arg.line, "preset " + nameTok.text + " sets '" +
                      arg.text + "' twice");
                return false;
            }

        if (!expectPunct('='))
            return false;

        const Token &v = peek();

        if (v.kind == Token::KNOB)
        {
            /* Named so the message says what to do instead. A preset
               bound to a knob is not a vector, and the two things a
               preset exists for both need it to be one. */
            error(v.line, "preset " + nameTok.text + ": '" + arg.text +
                  "' cannot be a knob; a preset is a fixed vector");
            return false;
        }

        if (v.kind != Token::NUMBER)
        {
            error(v.line, "preset " + nameTok.text + ": '" + arg.text +
                  "' wants a number");
            return false;
        }

        vec.push_back(std::make_pair(arg.text, take().num));

        if (!expectPunct(';'))
            return false;
    }

    if (vec.empty())
    {
        /* An empty preset is almost certainly half an edit, and a morph
           between two of them would sweep nothing at all -- silently,
           which is the failure worth refusing. */
        error(nameTok.line, "preset '" + nameTok.text + "' sets nothing");
        return false;
    }

    presets_[nameTok.text] = vec;

    return expectPunct(';');
}

/* `meter 4;' -- beats to a bar, and nothing else.
 *
 * It lets sections and chain starts be written in bars. A stage's
 * `period = 1 beats' means a beat here as it does everywhere.
 *
 * Before the first section or chain start in bars: both are folded to
 * beats as they are read, so a meter below either could not mean what
 * it says.
 */
bool
thcGenLoader::parseMeter (void)
{
    const Token &v = peek();

    if (v.kind != Token::NUMBER)
    {
        error(v.line, "meter wants a number of beats to a bar");
        return false;
    }

    Token n = take();

    if (sawSection_ || sawBarStart_)
    {
        error(n.line, "meter must come before the first section, cue "
              "or chain start in bars");
        return false;
    }

    if (n.num <= 0 || n.num != std::floor(n.num) || n.num > 64)
    {
        error(n.line, "meter is a whole number of beats, 1 to 64");
        return false;
    }

    meter_ = n.num;

    return expectPunct(';');
}

/* `section drop 16 bars { kick = 1; lead = 1.2; };' and `section end;'
 *
 * The arrangement (docs/GEN_FORMAT.md): where the piece goes, written
 * once and in order, instead of eight xform::form patterns under eight
 * chains that somebody has to keep in step by hand.
 *
 * A length in bars is folded to beats here, through `meter', so the
 * scheduler has one unit to convert and the tempo means the same thing
 * to a section as it does to a `period'. `s' is kept for a piece with no
 * pulse, where a bar is not a thing.
 *
 * The chain names inside are not resolved here. An arrangement belongs
 * at the top of a file, above the chains it arranges, so the names it
 * gives are almost always forward references; checkSections looks them
 * up once the file has been read, which is when the answer exists.
 */
bool
thcGenLoader::parseSection (thcScheduler *sched)
{
    const Token &n = peek();

    if (n.kind != Token::WORD)
    {
        error(n.line, "section wants a name");
        return false;
    }

    Token nameTok = take();

    if (sawSectionEnd_)
    {
        error(nameTok.line, "nothing comes after 'section end' or "
              "'section loop' -- the list is closed there");
        return false;
    }

    /* `section loop intro;' -- the list is closed, and goes round to
       the section it names rather than to the first, so what comes
       before that one is heard once. The name is spent the way `end'
       is: a section called `loop' would read as this to anyone. */
    if (nameTok.text == "loop")
    {
        if (peek().kind != Token::WORD)
        {
            error(nameTok.line, "'section loop' wants the name of the "
                  "section the list goes round to");
            return false;
        }

        Token to = take();
        const std::vector<thcSection> &secs = sched->sections();
        size_t k = 0;

        while (k < secs.size() && secs[k].name != to.text)
            k++;

        if (k == secs.size())
        {
            error(to.line, "'section loop " + to.text + "': there is no "
                  "section called " + to.text + " above it");
            return false;
        }

        sawSectionEnd_ = true;
        sched->loopSectionsFrom(k);

        return expectPunct(';');
    }

    /* `section end;' -- the list is closed. A section actually called
       `end' would read as this one to every person who opened the file,
       so the name is spent. */
    if (nameTok.text == "end")
    {
        if (!(peek().kind == Token::PUNCT && peek().text[0] == ';'))
        {
            error(nameTok.line, "'end' closes the section list and cannot "
                  "be the name of a section");
            return false;
        }

        if (!sawSection_)
        {
            error(nameTok.line,
                  "'section end' with no sections before it");
            return false;
        }

        sawSectionEnd_ = true;
        sched->endAfterSections(true);

        return expectPunct(';');
    }

    for (size_t i = 0; i < sched->sections().size(); i++)
        if (sched->sections()[i].name == nameTok.text)
        {
            error(nameTok.line, "section '" + nameTok.text +
                  "' is already declared");
            return false;
        }

    const Token &lenTok = peek();

    if (lenTok.kind != Token::NUMBER)
    {
        error(lenTok.line, "section '" + nameTok.text +
              "' wants a length");
        return false;
    }

    Token len = take();

    if (peek().kind != Token::WORD ||
        (peek().text != "bars" && peek().text != "beats" &&
         peek().text != "b" && peek().text != "s"))
    {
        error(len.line, "section '" + nameTok.text + "' is a length; "
              "write a unit (bars, beats or s)");
        return false;
    }

    Token unit = take();

    if (len.num <= 0)
    {
        error(len.line, "section '" + nameTok.text +
              "' lasts no time at all");
        return false;
    }

    thcSection sec;

    sec.name = nameTok.text;
    sec.beats = unit.text != "s";
    sec.length = unit.text == "bars" ? len.num * meter_ : len.num;

    /* `hold': the section plays again rather than giving way, until a
       cue moves the piece on. */
    if (peek().kind == Token::WORD && peek().text == "hold")
    {
        take();
        sec.hold = true;
    }

    if (!expectPunct('{'))
        return false;

    while (true)
    {
        const Token &t = peek();

        if (t.kind == Token::PUNCT && t.text[0] == '}')
        {
            take();
            break;
        }

        if (t.kind == Token::END)
        {
            error(t.line, "unterminated section '" + sec.name + "'");
            return false;
        }

        /* `@energy = 0.8;': a knob set as the section begins. */
        if (t.kind == Token::KNOB)
        {
            Token k = take();

            for (const auto &e : sec.knobs)
                if (e.first == k.text)
                {
                    error(k.line, "section " + sec.name + " sets @" +
                          k.text + " twice");
                    return false;
                }

            if (!expectPunct('='))
                return false;

            if (peek().kind != Token::NUMBER)
            {
                error(peek().line, "section " + sec.name + ": @" + k.text +
                      " wants a number");
                return false;
            }

            sec.knobs.push_back(std::make_pair(k.text, take().num));

            if (!expectPunct(';'))
                return false;

            continue;
        }

        if (t.kind != Token::WORD)
        {
            error(t.line, "section " + sec.name +
                  ": expected a chain name or a knob");
            return false;
        }

        Token chain = take();

        for (size_t i = 0; i < sec.levels.size(); i++)
            if (sec.levels[i].first == chain.text)
            {
                error(chain.line, "section " + sec.name + " sets '" +
                      chain.text + "' twice");
                return false;
            }

        if (!expectPunct('='))
            return false;

        const Token &v = peek();

        if (v.kind != Token::NUMBER)
        {
            /* A knob here would make the arrangement something that
               changes while the piece plays, which is not what a
               section is: it is the shape the piece has. */
            error(v.line, "section " + sec.name + ": '" + chain.text +
                  "' wants a number -- 0 to mute it, 1 as written");
            return false;
        }

        Token level = take();

        if (level.num < 0)
        {
            error(level.line, "section " + sec.name + ": '" + chain.text +
                  "' cannot be negative");
            return false;
        }

        sec.levels.push_back(std::make_pair(chain.text, level.num));

        if (!expectPunct(';'))
            return false;
    }

    sawSection_ = true;
    sectionLines_.push_back(nameTok.line);
    sched->addSection(sec);

    return expectPunct(';');
}

/* `cue @act 1 bars;' -- the arrangement follows a knob.
 *
 * When @act moves, the section it names begins at the next grid line:
 * 1 is the first section, and 0 -- or a number past the last -- names
 * none, so a knob at rest cues nothing. Written with no grid, `cue
 * @act;', the section playing finishes first. The knob is how a game
 * reaches a piece -- a slider in the panel, a host parameter, a CC --
 * and a chain may write it as well, which makes the arrangement itself
 * something composed.
 *
 * The grid is folded to beats as it is read, as a section's length is,
 * so a later meter is refused for the same reason.
 */
bool
thcGenLoader::parseCue (thcScheduler *sched)
{
    const Token &k = peek();

    if (k.kind != Token::KNOB)
    {
        error(k.line, "cue wants the knob it follows, as @name");
        return false;
    }

    Token knobTok = take();
    thArg *knob = sched->knob(knobTok.text);

    if (knob == NULL)
    {
        error(knobTok.line, "'@" + knobTok.text + "' is not a declared knob");
        return false;
    }

    if (sawCue_)
    {
        error(knobTok.line, "a piece follows one cue knob; this one has "
              "one already");
        return false;
    }

    double grid = 0;

    if (peek().kind == Token::NUMBER)
    {
        Token len = take();

        if (peek().kind != Token::WORD ||
            (peek().text != "bars" && peek().text != "beats" &&
             peek().text != "b"))
        {
            error(len.line, "cue: the grid is a length in bars or beats");
            return false;
        }

        Token unit = take();

        if (len.num <= 0)
        {
            error(len.line, "cue: a grid of no length is no grid; leave "
                  "it out to wait for the section's end");
            return false;
        }

        if (unit.text == "bars")
            sawBarStart_ = true;

        grid = unit.text == "bars" ? len.num * meter_ : len.num;
    }

    sawCue_ = true;
    sched->cueOnKnob(knob, grid);

    return expectPunct(';');
}

/* `instrument pad { dsp "amb01.dsp"; a = 900 ms; fmin = 0.06; };'
 *
 * The block that makes a piece self-contained. Until this existed, a
 * .gen named MIDI channels and left what was on them to whoever opened
 * the file -- which is why every shipped piece carries a paragraph at
 * the top saying what to go and load first, and why "open it and press
 * play" was never true of any of them.
 *
 * The shape is a .patch said out loud: a graph, then the values that
 * make it this instrument rather than that graph's defaults. Two things
 * a .patch cannot do, and this can:
 *
 *  - The values carry units. A .patch stores every chanarg already
 *    folded, which is how you end up with `a 39690' in a file people
 *    are supposed to read. Here it is `a = 900 ms', and the fold
 *    happens against the arg's own declared unit at the rate the synth
 *    is running -- see thcScheduler::applyInstrument, which is also
 *    where a unit that does not match the arg gets refused.
 *  - It has a name, and a sink can bind to the name. That is the whole
 *    point: routing stops being a number the author and the listener
 *    have to agree about out of band.
 *
 *  - A value may be a knob. `fmin = @warmth;' is the same @warmth a
 *    stage param binds to, reaching a composer and an instrument from
 *    one slider, and the reason this block and the chains below it
 *    belong in one file at all. The binding carries a unit exactly as a
 *    literal does, because the number in a
 *    knob is exactly as unitless as the number in a file; what a unit
 *    means is checked where the value lands, in
 *    thcScheduler::applyInstrument.
 *
 * The graph may also be written inline, `dsp { ... }': see
 * parseInlineDsp.
 */
/* `a = 900 ms;' or `delay = @throw ms;', inside an instrument block or
 * inside the effect block within it.
 *
 * `prefix' is empty for the instrument's own values and TH_EFFECT_PREFIX for
 * the effect's, and it goes on the *name*, so that one list of values reaches
 * two chanarg maps and thcScheduler writes both through the one call it
 * already makes. `fx.delay' is the string the engine takes.
 */
std::string
thcGenLoader::inlineGraphName (const std::string &instrument,
                               const std::string &body)
{
    /* FNV-1a: the same answer on every platform and in the browser, which
       std::hash does not promise. */
    uint32_t h = 2166136261u;

    for (size_t i = 0; i < body.size(); i++)
        h = (h ^ (unsigned char)body[i]) * 16777619u;

    char hex[9];

    snprintf(hex, sizeof(hex), "%08x", (unsigned)h);

    return instrument + "#" + hex + ".dsp";
}

/* `dsp { node osc osc::simple { ... }; io out; };' -- the graph written
 * where it is played rather than named. Checked here by .dsp's own grammar
 * (thDspCheck), so a mistake in it is reported among the piece's errors
 * against the piece's lines; loaded later, under inlineGraphName, by the
 * same paths a file goes through. Plugins are looked up then, not here. */
bool
thcGenLoader::parseInlineDsp (const std::string &label, thcInstrument &inst,
                              bool effect)
{
    const Token open = peek();
    const auto byOff = [](const thLexToken &t, size_t off)
                       { return t.off < off; };
    size_t a = std::lower_bound(raw_.begin(), raw_.end(), open.off, byOff) -
               raw_.begin();
    size_t b = a + 1;
    int depth = 1;

    for (; raw_[b].kind != thLexToken::END; b++)
    {
        if (raw_[b].kind != thLexToken::PUNCT)
            continue;

        if (raw_[b].text == "{")
            depth++;
        else if (raw_[b].text == "}" && --depth == 0)
            break;
    }

    if (depth != 0)
    {
        error(open.line, label + ": the graph's '{' is never closed");
        return false;
    }

    std::vector<thLexToken> graph(raw_.begin() + a + 1, raw_.begin() + b);
    thLexToken end = raw_[b];

    end.kind = thLexToken::END;
    graph.push_back(end);

    if (!thDspCheck(graph, [this](int at, const std::string &msg)
                           { error(at, msg); }))
        return false;

    /* Padded to the line the graph starts on, so a load that fails later
       reports the piece's line numbers too. */
    const std::string body = source_.substr(raw_[a].end,
                                            raw_[b].off - raw_[a].end);

    std::string &name = effect ? inst.effect : inst.dsp;

    name = inlineGraphName(label, body);
    inst.graphs.push_back(
        thUtil::addGraphText(name, std::string(open.line - 1, '\n') + body));

    pos_ = std::lower_bound(tokens_.begin(), tokens_.end(), raw_[b].end,
                            [](const Token &t, size_t off)
                            { return t.off < off; }) - tokens_.begin();

    return true;
}

bool
thcGenLoader::parseInstrumentValue (thcScheduler *sched, thcInstrument &inst,
                                    const std::string &where,
                                    const Token &key,
                                    const std::string &prefix)
{
    const std::string name = prefix + key.text;

    for (size_t i = 0; i < inst.args.size(); i++)
        if (inst.args[i].name == name)
        {
            error(key.line, where + " sets '" + name + "' twice");
            return false;
        }

    if (!expectPunct('='))
        return false;

    const Token &v = peek();

    if (v.kind != Token::NUMBER && v.kind != Token::KNOB)
    {
        error(v.line, where + ": '" + name + "' wants a number or a "
              "knob");
        return false;
    }

    thcInstrumentArg a;
    Token val = take();

    a.name = name;

    if (val.kind == Token::KNOB)
    {
        /* Declared first, like everywhere else a knob is named. */
        if (sched->knob(val.text) == NULL)
        {
            error(val.line, "'@" + val.text + "' is not a declared knob");
            return false;
        }

        a.knob  = val.text;
        a.value = 0;
    }
    else
        a.value = val.num;

    /* The units .dsp folds (thUnits.h). Which unit an arg wants is the
       arg's own business and is checked when the value lands -- here we
       only record what was written. `beats' fold at the piece's tempo
       when the value is applied.
     *
       A knob binding carries one for exactly the same reason a
       literal does. The number a knob holds is as unitless as the
       number in the file, so `a = @attack' with nothing after it
       would be a slider quietly running in samples; the unit says
       what the knob's numbers mean, and it is applied on every move
       rather than once. */
    if (peek().kind == Token::WORD &&
        (peek().text == "ms" ||
         (peek().text != "Hz" && thUnitWord(peek().text) != NULL)))
        a.units = take().text;
    else if (peek().kind == Token::PUNCT && peek().text[0] == '%')
    {
        take();
        a.units = "%";
    }

    inst.args.push_back(a);

    return expectPunct(';');
}

/* `side = carrier;' inside an effect block.
 *
 * The second thing an effect can hear. An effect is handed the sum of its own
 * channel's voices and nothing else, which is enough for a delay and not
 * enough for anything that compares two signals: a vocoder wants a carrier
 * and a modulator, a compressor keyed off the kick wants the kick. This names
 * the other one, by instrument, and the engine writes that channel's output
 * into the effect graph's side0..side<N-1>.
 *
 * An instrument, declared before it is named, like a scale or a preset --
 * which is also what makes a ring impossible to write: an instrument cannot
 * name itself, because it is not declared until its own block is closed, and
 * it cannot name a later one at all. The engine refuses a cycle again at
 * load, because a host may put an effect anywhere.
 *
 * The number behind the name is not known yet. Channels are allocated after
 * the whole file has been read -- see allocateChannels -- so what is recorded
 * here is the name, and the channel is filled in there with the sinks'.
 */
bool
thcGenLoader::parseEffectSide (thcInstrument &inst, const std::string &where,
                               const Token &key, bool sideOK)
{
    if (!sideOK)
    {
        error(key.line, where + " cannot name a side: it is on the mix, "
              "which is every channel already");
        return false;
    }

    if (!inst.side.empty())
    {
        error(key.line, where + "'s effect names two sides");
        return false;
    }

    if (!expectPunct('='))
        return false;

    const Token &v = peek();

    if (v.kind != Token::WORD)
    {
        error(v.line, where + ": 'side' wants the name of an instrument");
        return false;
    }

    Token val = take();

    if (instruments_.find(val.text) == instruments_.end())
    {
        error(val.line, where + ": '" + val.text + "' is not a declared "
              "instrument");
        return false;
    }

    inst.side = val.text;

    return expectPunct(';');
}

/* `effect "echo.dsp" { delay = 375 ms; feedback = 0.45; };'
 *
 * The second graph an instrument can name: not the one that makes its notes
 * but the one that runs on the sum of them, once per window, whether or not
 * a note is sounding. A delay throw that outlives the note is the case --
 * docs/DSP_FORMAT.md's "An effect graph" says what one is.
 *
 * Inside the instrument block rather than beside it, because an effect
 * belongs to a channel and it is the instrument that has one. The values are
 * the effect's chanargs and are recorded under `fx.' so that they cannot
 * collide with the instrument's; everything else about them -- units, knob
 * bindings, when they are checked -- is what a value in this block already
 * is.
 *
 * The braces are optional: an effect with nothing to say is
 * `effect "echo.dsp";'.
 */
bool
thcGenLoader::parseInstrumentEffect (thcScheduler *sched, thcInstrument &inst,
                                     const std::string &where,
                                     const Token &key,
                                     const std::string &prefix,
                                     bool sideOK)
{
    if (!inst.effect.empty())
    {
        error(key.line, where + " names two effects");
        return false;
    }

    /* `effect { dsp { ... }; delay = 375 ms; };' -- the instrument block's
       own shape, which is what gives the graph somewhere to be written
       inline: in `effect "x.dsp" { }' the braces already hold the values. */
    const bool block = peek().kind == Token::PUNCT && peek().text == "{";

    if (!block)
    {
        const Token &v = peek();

        if (v.kind != Token::STRING)
        {
            error(v.line, where + ": effect wants a quoted filename or a "
                  "block with a dsp in it");
            return false;
        }

        Token file = take();

        if (file.text.empty())
        {
            error(file.line, where + ": effect wants a filename");
            return false;
        }

        inst.effect = file.text;
    }

    if (peek().kind == Token::PUNCT && peek().text[0] == '{')
    {
        take();

        while (true)
        {
            const Token &t = peek();

            if (t.kind == Token::PUNCT && t.text[0] == '}')
            {
                take();
                break;
            }

            if (t.kind == Token::END)
            {
                error(t.line, "unterminated effect in " + where);
                return false;
            }

            if (t.kind != Token::WORD)
            {
                error(t.line, where + ": expected a chanarg name inside "
                      "effect");
                return false;
            }

            Token inner = take();

            if (block && inner.text == "dsp")
            {
                if (!inst.effect.empty())
                {
                    error(inner.line, where + " names two effect graphs");
                    return false;
                }

                if (peek().kind == Token::PUNCT && peek().text == "{")
                {
                    if (!parseInlineDsp(prefix.empty() ? "mix"
                                                       : inst.name + ".fx",
                                        inst, true))
                        return false;
                }
                else if (peek().kind == Token::STRING && !peek().text.empty())
                    inst.effect = take().text;
                else
                {
                    error(peek().line, where + ": dsp wants a quoted "
                          "filename or a graph in braces");
                    return false;
                }

                if (!expectPunct(';'))
                    return false;

                continue;
            }

            /* A keyword inside the block, for the reason `dsp' and `effect'
               are keywords outside it: what it names is another instrument
               rather than a number, and an effect that declared a chanarg
               called @side would otherwise shadow it. */
            if (inner.text == "side")
            {
                if (!parseEffectSide(inst, where, inner, sideOK))
                    return false;

                continue;
            }

            if (!parseInstrumentValue(sched, inst, where, inner, prefix))
                return false;
        }
    }

    if (block && inst.effect.empty())
    {
        error(key.line, where + ": the effect names no dsp");
        return false;
    }

    return expectPunct(';');
}

/* `midiin = N;' or `midiin = N { low = NOTE; high = NOTE; };', its keyword
   taken: a note name or number at each end, either end left out. */
bool
thcGenLoader::parseMidiIn (thcInstrument &inst, const std::string &where)
{
    thcMidiIn in = { 0, 0, 127 };

    if (!expectPunct('='))
        return false;

    const Token chan = take();

    if (chan.kind != Token::NUMBER || chan.num != std::floor(chan.num) ||
        chan.num < 1 || chan.num > TH_MIDI_CHANNELS)
    {
        error(chan.line, where + ": midiin wants a MIDI channel, a whole "
              "number 1-" + std::to_string(TH_MIDI_CHANNELS));
        return false;
    }

    in.channel = (int)chan.num - 1;

    if (peek().kind == Token::PUNCT && peek().text[0] == '{')
    {
        const int line = take().line;
        bool gotLow = false, gotHigh = false;

        while (!(peek().kind == Token::PUNCT && peek().text[0] == '}'))
        {
            const Token field = take();

            if (field.kind != Token::WORD ||
                (field.text != "low" && field.text != "high"))
            {
                error(field.line, where + ": midiin takes low and high, "
                      "not '" + field.text + "'");
                return false;
            }

            bool &got = field.text == "low" ? gotLow : gotHigh;

            if (got)
            {
                error(field.line, where + ": midiin sets " + field.text +
                      " twice");
                return false;
            }

            if (!expectPunct('='))
                return false;

            const Token v = take();
            std::vector<int> notes;
            std::string bad;
            int note = -1;

            if (v.kind == Token::NUMBER && v.num == std::floor(v.num) &&
                v.num >= 0 && v.num <= 127)
                note = (int)v.num;
            else if ((v.kind == Token::WORD || v.kind == Token::STRING) &&
                     thParseNoteList(v.text, notes, bad) &&
                     notes.size() == 1 && notes[0] >= 0 && notes[0] <= 127)
                note = notes[0];

            if (note < 0)
            {
                error(v.line, where + ": midiin's " + field.text +
                      " wants a note, a name like C4 or a number 0-127, "
                      "not '" + v.text + "'");
                return false;
            }

            (field.text == "low" ? in.lo : in.hi) = note;
            got = true;

            if (!expectPunct(';'))
                return false;
        }

        take();

        if (in.lo > in.hi)
        {
            error(line, where + ": midiin's low is above its high");
            return false;
        }
    }

    inst.midiIns.push_back(in);
    return expectPunct(';');
}

/* One of an instrument's MIDI statements, its keyword already taken:
 *
 *   midi "Surge XT";           the port, matched by name by the host
 *   midichannel = 3;           the device's channel, 1-16
 *   midiprogram = 12;          a program change sent on apply, 1-128
 *   cc cutoff = 74;            chanarg `cutoff' as controller 74
 *   cc cutoff = 74 { min = 60; max = 12000; };
 *                              scaled from that range onto 0..127
 *   bend wheel { min = -2; max = 2; };
 *                              onto the pitch wheel, min down, max up
 *   midiin = 3;                live input on MIDI channel 3 plays this
 *   midiin = 3 { low = C4; high = 72; };
 *                              ...its keys from low to high, inclusive
 *
 * Numbered from 1 as a device's front panel numbers them, as `channel =
 * N' in a sink is. Controllers stop at 119: 120-127 are the channel mode
 * messages, and a chain sending All Notes Off by accident is not a
 * mapping anybody meant. */
bool
thcGenLoader::parseInstrumentMidi (thcInstrument &inst,
                                   const std::string &where,
                                   const Token &key)
{
    if (key.text == "midi")
    {
        if (!inst.midi.empty())
        {
            error(key.line, where + " names two midi ports");
            return false;
        }

        const Token &v = peek();

        if (v.kind != Token::STRING || v.text.empty())
        {
            error(v.line, where + ": midi wants a quoted port name");
            return false;
        }

        inst.midi = take().text;
        return expectPunct(';');
    }

    auto wholeIn = [this, &where](const Token &v, const std::string &what,
                                  int lo, int hi, int &out) -> bool
    {
        if (v.kind != Token::NUMBER || v.num != std::floor(v.num) ||
            v.num < lo || v.num > hi)
        {
            error(v.line, where + ": " + what + " wants a whole number " +
                  std::to_string(lo) + "-" + std::to_string(hi));
            return false;
        }

        out = (int)v.num;
        return true;
    };

    if (key.text == "midichannel" || key.text == "midiprogram")
    {
        const bool chan = key.text == "midichannel";
        int &field = chan ? inst.midiChannel : inst.midiProgram;
        int n;

        if (field >= 0)
        {
            error(key.line, where + " sets " + key.text + " twice");
            return false;
        }

        if (!expectPunct('=') ||
            !wholeIn(take(), key.text, 1, chan ? 16 : 128, n))
            return false;

        field = n - 1;
        return expectPunct(';');
    }

    if (key.text == "midiin")
        return parseMidiIn(inst, where);

    /* cc, or bend: the same mapping, onto a controller or onto the pitch
       wheel. A bend's range is -1..1 unless it says, so a chain sending
       -1, 0 and 1 is down, centered and up by whatever the device's bend
       range is. */
    const bool bend = key.text == "bend";
    const Token &nameTok = peek();

    if (nameTok.kind != Token::WORD)
    {
        error(nameTok.line, where + ": " + key.text + " wants a chanarg name");
        return false;
    }

    thcMidiCC cc;

    cc.name = take().text;

    for (const thcMidiCC &other : inst.ccs)
    {
        if (other.name == cc.name)
        {
            error(nameTok.line, where + " maps '" + cc.name + "' twice");
            return false;
        }

        if (bend && other.bend)
        {
            error(nameTok.line, where + " bends twice: '" + other.name +
                  "' and '" + cc.name + "'");
            return false;
        }
    }

    if (bend)
    {
        cc.bend = true;
        cc.cc = -1;
        cc.min = -1;
        cc.max = 1;
    }
    else if (!expectPunct('=') || !wholeIn(take(), "cc", 0, 119, cc.cc))
        return false;

    /* "instrument lead: cc cutoff", for the errors below. */
    const std::string mapping = where + ": " + key.text + " " + cc.name;

    if (peek().kind == Token::PUNCT && peek().text[0] == '{')
    {
        take();

        bool gotMin = false, gotMax = false;

        while (!(peek().kind == Token::PUNCT && peek().text[0] == '}'))
        {
            const Token &k = peek();

            if (k.kind != Token::WORD || (k.text != "min" && k.text != "max"))
            {
                error(k.line, mapping + " takes min and max");
                return false;
            }

            Token field = take();
            bool &got = field.text == "min" ? gotMin : gotMax;

            if (got)
            {
                error(field.line, mapping + " sets " + field.text +
                      " twice");
                return false;
            }

            if (!expectPunct('='))
                return false;

            const Token &v = peek();

            if (v.kind != Token::NUMBER)
            {
                error(v.line, mapping + " " + field.text +
                      " wants a number");
                return false;
            }

            (field.text == "min" ? cc.min : cc.max) = take().num;
            got = true;

            if (!expectPunct(';'))
                return false;
        }

        take();

        if (!(cc.max > cc.min))
        {
            error(nameTok.line, mapping + " wants a max above its min");
            return false;
        }
    }

    inst.ccs.push_back(cc);
    return expectPunct(';');
}

bool
thcGenLoader::parseInstrument (thcScheduler *sched)
{
    const Token &n = peek();

    if (n.kind != Token::WORD)
    {
        error(n.line, "instrument wants a name");
        return false;
    }

    Token nameTok = take();

    if (instruments_.find(nameTok.text) != instruments_.end())
    {
        error(nameTok.line, "instrument '" + nameTok.text +
              "' is already declared");
        return false;
    }

    if (!expectPunct('{'))
        return false;

    thcInstrument inst;

    inst.name = nameTok.text;

    while (true)
    {
        const Token &t = peek();

        if (t.kind == Token::PUNCT && t.text[0] == '}')
        {
            take();
            break;
        }

        if (t.kind == Token::END)
        {
            error(t.line, "unterminated instrument '" + nameTok.text + "'");
            return false;
        }

        if (t.kind != Token::WORD)
        {
            error(t.line, "instrument " + nameTok.text +
                  ": expected 'dsp' or a chanarg name");
            return false;
        }

        Token key = take();

        /* `loop.file = "talk.wav";' -- a text arg of a node in the graph,
           the wav a sampler plays, which no chanarg can carry. A node and
           an arg rather than a chanarg name, because a .dsp offers no
           name for it: a filename is not a control. */
        if (peek().kind == Token::PUNCT && peek().text == ".")
        {
            take();

            const Token &argTok = peek();

            if (argTok.kind != Token::WORD)
            {
                error(argTok.line, "instrument " + nameTok.text + ": " +
                      key.text + ". wants an arg name");
                return false;
            }

            thcInstrumentText text;

            text.node = key.text;
            text.arg = take().text;

            if (!expectPunct('='))
                return false;

            const Token &v = peek();

            if (v.kind != Token::STRING)
            {
                error(v.line, "instrument " + nameTok.text + ": " +
                      text.node + "." + text.arg + " wants a quoted name; "
                      "a number goes on a chanarg");
                return false;
            }

            text.value = take().text;

            for (size_t k = 0; k < inst.texts.size(); k++)
                if (inst.texts[k].node == text.node &&
                    inst.texts[k].arg == text.arg)
                {
                    error(key.line, "instrument " + nameTok.text + " sets " +
                          text.node + "." + text.arg + " twice");
                    return false;
                }

            inst.texts.push_back(text);

            if (!expectPunct(';'))
                return false;

            continue;
        }

        /* `dsp' is a keyword inside this block rather than a chanarg
           that happens to take a string. A graph called @dsp would be a
           strange thing to declare and this would shadow it; naming the
           graph is what an instrument is *for*, so it gets the word. */
        if (key.text == "dsp")
        {
            if (!inst.dsp.empty())
            {
                error(key.line, "instrument " + nameTok.text +
                      " names two dsp files");
                return false;
            }

            const Token &v = peek();

            if (v.kind == Token::PUNCT && v.text == "{")
            {
                if (!parseInlineDsp(nameTok.text, inst))
                    return false;

                if (!expectPunct(';'))
                    return false;

                continue;
            }

            if (v.kind != Token::STRING)
            {
                error(v.line, "instrument " + nameTok.text +
                      ": dsp wants a quoted filename or a graph in braces");
                return false;
            }

            Token file = take();

            if (file.text.empty())
            {
                error(file.line, "instrument " + nameTok.text +
                      ": dsp wants a filename");
                return false;
            }

            inst.dsp = file.text;

            if (!expectPunct(';'))
                return false;

            continue;
        }

        /* The device this instrument is played on, where a port answers
           to the name; see thcInstrument::midi. Keywords, like `dsp',
           because they say where the notes go rather than what a graph
           reads. */
        /* `cc' and `bend' are mappings only with a name after them:
           `bend = 2;' is a graph's chanarg of that name, as it always was,
           and four shipped pieces set one. */
        const bool mapping = (key.text == "cc" || key.text == "bend") &&
                             peek().kind == Token::WORD;

        if (key.text == "midi" || key.text == "midichannel" ||
            key.text == "midiprogram" || key.text == "midiin" || mapping)
        {
            if (!parseInstrumentMidi(inst, "instrument " + nameTok.text,
                                     key))
                return false;

            continue;
        }

        /* A keyword for the same reason `dsp' is one: what it names is a
           file, and an instrument that declared a chanarg called @effect
           would otherwise shadow it. */
        if (key.text == "effect")
        {
            if (!parseInstrumentEffect(sched, inst,
                                       "instrument " + nameTok.text, key,
                                       TH_EFFECT_PREFIX, true))
                return false;

            continue;
        }

        /* `send = 0.3;': how much of this channel goes to the master
           effect's send<N>. The channel's rather than the graph's, so it is
           written under the effect's prefix the engine files it under --
           see TH_SEND_ARG -- and a knob or a chain reaches it as `fx.send'. */
        if (key.text == TH_SEND_ARG)
        {
            if (!parseInstrumentValue(sched, inst,
                                      "instrument " + nameTok.text, key,
                                      TH_EFFECT_PREFIX))
                return false;

            continue;
        }

        if (key.text == "tuning")
        {
            if (inst.tuning)
            {
                error(key.line, "instrument " + nameTok.text +
                      " names two tunings");
                return false;
            }

            if (!expectPunct('='))
                return false;

            if (peek().kind != Token::WORD)
            {
                error(peek().line, "instrument " + nameTok.text +
                      ": tuning wants a tuning's name");
                return false;
            }

            const Token v = take();
            const auto found = tunings_.find(v.text);

            if (found == tunings_.end())
            {
                if (!failedTunings_.count(v.text))
                    error(v.line, "no tuning called '" + v.text +
                          "' has been declared");
                return false;
            }

            inst.tuning = found->second;
            inst.tuningText = tuningTexts_[v.text];

            if (!expectPunct(';'))
                return false;

            continue;
        }

        if (!parseInstrumentValue(sched, inst, "instrument " + nameTok.text,
                                  key, ""))
            return false;
    }

    if (!inst.texts.empty() && inst.dsp.empty())
    {
        error(nameTok.line, "instrument '" + nameTok.text + "' sets " +
              inst.texts[0].node + "." + inst.texts[0].arg +
              " but names no dsp to set it in");
        return false;
    }

    if (inst.dsp.empty() && inst.midi.empty())
    {
        /* An instrument with values and no graph is half an edit. It
           would allocate a channel, load nothing onto it, and then fail
           to find every arg it names -- five confusing errors instead of
           the one true one. */
        error(nameTok.line, "instrument '" + nameTok.text +
              "' names no dsp");
        return false;
    }

    if (inst.midi.empty() &&
        (inst.midiChannel >= 0 || inst.midiProgram >= 0 || !inst.ccs.empty()))
    {
        error(nameTok.line, "instrument '" + nameTok.text + "' sets MIDI "
              "details but names no midi port");
        return false;
    }

    /* No default: two instruments on one device would both land on its
       channel 1 and play each other's notes. */
    if (!inst.midi.empty() && inst.midiChannel < 0)
    {
        error(nameTok.line, "instrument '" + nameTok.text + "' names a "
              "midi port and no midichannel");
        return false;
    }

    /* The args are the graph's. With no graph to read them, they would be
       refused at apply as chanargs nothing declares -- and a chanarg a
       chain sends is what `cc' maps. */
    if (inst.dsp.empty() && !inst.args.empty())
    {
        error(nameTok.line, "instrument '" + nameTok.text + "' sets '" +
              inst.args[0].name + "' and has no dsp to set it on; a chain's "
              "chanarg reaches a device through `cc'");
        return false;
    }

    instruments_[nameTok.text] = sched->addInstrument(inst);
    instrumentLines_.push_back(nameTok.line);

    return expectPunct(';');
}

/* `effect "fx/limiter.dsp" { ceiling = 0.9; };' at the top level.
 *
 * The same clause an instrument carries, aimed at the mix instead of at a
 * channel: after every voice on every channel has been summed and before the
 * master gain and the limiter. A reverb belongs here -- one room rather than
 * one per channel, each paying for its own -- and a limiter can be nowhere
 * else, since the thing it is limiting is the sum.
 *
 * Its values carry no `fx.' prefix. That prefix exists to keep an
 * instrument's chanargs and its effect's apart on one channel, and on the mix
 * there is no instrument to collide with.
 */
bool
thcGenLoader::parseMasterEffect (thcScheduler *sched, const Token &key)
{
    if (!sched->masterEffect().effect.empty())
    {
        error(key.line, "the piece names two master effects");
        return false;
    }

    thcInstrument master;

    master.name = "the mix";
    master.channel = -1;

    if (!parseInstrumentEffect(sched, master, "the master effect", key, "",
                               false))
        return false;

    sched->setMasterEffect(master.effect, master.args, master.graphs);

    return true;
}

bool
thcGenLoader::parseChain (thcScheduler *sched)
{
    const Token &n = peek();

    if (n.kind != Token::WORD)
    {
        error(n.line, "chain wants a name");
        return false;
    }

    Token nameTok = take();

    if (!expectPunct('{'))
        return false;

    /* A room's commands find their chain by name, as they do a stage. */
    for (size_t i = 0; i < sched->chainCount(); i++)
        if (sched->chain(i)->name == nameTok.text)
        {
            error(nameTok.line, "two chains are named " + nameTok.text);
            return false;
        }

    size_t chain = sched->addChain(nameTok.text);
    bool sawSink = false;
    bool itemFailed = false;    /* a stage or sink refused, and said why */
    bool sawGenerator = false;
    bool sawInput = false;
    bool sawStart = false;
    bool sawSeed = false;
    bool sawStage = false;
    bool ok = true;

    stageReading_.clear();
    knobsRead_.clear();
    knobsWritten_.clear();

    while (true)
    {
        const Token &t = peek();

        if (t.kind == Token::PUNCT && t.text[0] == '}')
        {
            take();
            break;
        }

        if (t.kind == Token::END)
        {
            error(t.line, "chain " + nameTok.text + ": unterminated body");
            return false;
        }

        if (t.kind != Token::WORD)
        {
            error(t.line, "chain " + nameTok.text +
                  ": expected start, seed, input, stage or sink");
            return false;
        }

        if (t.text == "start")
        {
            take();

            if (sawSink)
            {
                error(t.line, "chain " + nameTok.text +
                      ": start after sink (sinks come last)");
                return false;
            }

            if (sawStart)
            {
                error(t.line, "chain " + nameTok.text + " sets start twice");
                return false;
            }

            if (!expectPunct('='))
                return false;

            const Token &value = peek();

            if (value.kind != Token::NUMBER || !std::isfinite(value.num) ||
                value.num < 0)
            {
                error(value.line, "chain " + nameTok.text +
                      ": start wants a nonnegative time");
                return false;
            }

            Token number = take();
            const Token &word = peek();

            if (word.kind != Token::WORD ||
                (word.text != "s" && word.text != "ms" &&
                 word.text != "beats" && word.text != "b" &&
                 word.text != "bars"))
            {
                error(word.line, "chain " + nameTok.text +
                      ": start needs a unit (s, ms, beats or bars)");
                return false;
            }

            Token unit = take();

            if (!expectPunct(';'))
                return false;

            const bool beats = unit.text == "beats" || unit.text == "b" ||
                               unit.text == "bars";
            double at = number.num;

            if (unit.text == "ms")
                at /= 1000.0;
            else if (unit.text == "bars")
            {
                at *= meter_;
                sawBarStart_ = true;
            }

            if (!std::isfinite(at))
            {
                error(number.line, "chain " + nameTok.text +
                      ": start is too large");
                return false;
            }

            sched->setChainStart(chain, at, beats);
            sawStart = true;
            continue;
        }

        if (t.text == "seed")
        {
            take();

            if (sawSink)
            {
                error(t.line, "chain " + nameTok.text +
                      ": seed after sink (sinks come last)");
                return false;
            }

            /* Its stages are seeded as they are added (setChainSeed). */
            if (sawStage)
            {
                error(t.line, "chain " + nameTok.text +
                      ": seed must come before its stages");
                return false;
            }

            if (sawSeed)
            {
                error(t.line, "chain " + nameTok.text + " sets seed twice");
                return false;
            }

            const Token &n = peek();

            if (n.kind != Token::NUMBER || n.num < 0 ||
                n.num > 4294967295.0 || n.num != std::floor(n.num))
            {
                error(n.line, "chain " + nameTok.text +
                      ": seed is a whole number, 0 to 4294967295");
                return false;
            }

            sched->setChainSeed(chain, (unsigned)take().num);
            sawSeed = true;

            if (!expectPunct(';'))
                return false;

            continue;
        }

        if (t.text == "input")
        {
            take();

            const Token &w = peek();

            if (w.kind != Token::WORD || w.text != "midi")
            {
                error(w.line, "the only input there is is 'input midi'");
                return false;
            }

            take();

            if (!expectPunct(';'))
                return false;

            sched->setChainInput(chain, true);
            sawInput = true;
            continue;
        }

        if (t.text == "stage")
        {
            take();
            sawStage = true;

            /* Textual order IS execution order, and sinks end a chain;
               a stage after a sink would execute somewhere the file
               does not say. */
            if (sawSink)
            {
                error(t.line, "chain " + nameTok.text +
                      ": stage after sink (sinks come last)");
                return false;
            }

            const size_t stageAt = pos_;

            if (!parseStageBlock(sched, chain, nameTok.text))
            {
                ok = false;
                itemFailed = true;
                pos_ = stageAt;
                skipStatement();
            }
            else
            {
                thcChain *c = sched->chain(chain);

                /* The placement's role, not the module's capability: a
                   dual-entry plugin placed as xform:: does not tick,
                   and must not satisfy "this chain has a clock". */
                if (c != NULL && !c->stages.empty() &&
                    c->stages.back()->ticks)
                    sawGenerator = true;
            }
            continue;
        }

        if (t.text == "sink")
        {
            take();

            /* Past the whole of a sink that failed, as load() is past the
               whole of a statement. */
            const size_t sinkAt = pos_;

            if (!parseSinkBlock(sched, chain))
            {
                ok = false;
                itemFailed = true;
                pos_ = sinkAt;
                skipStatement();
            }
            else
                sawSink = true;
            continue;
        }

        error(t.line, "chain " + nameTok.text + ": unknown item '" +
              t.text + "'");
        return false;
    }

    if (!expectPunct(';'))
        ok = false;

    /* What a chain lacks is not worth saying when the stage or sink that
       would have supplied it has already said why it is not there. */
    if (!sawSink && !itemFailed)
    {
        error(nameTok.line, "chain " + nameTok.text + " has no sink");
        ok = false;
    }

    /* A stage reading a knob its own chain writes: every value the chain
       puts out moves what the chain does next. Refused with both names,
       since the stage and the sink can be a screen apart. Another chain
       may read it -- that is what the sink is for. */
    for (const auto &w : knobsWritten_)
        for (const auto &r : knobsRead_)
            if (r.first == w.first)
            {
                error(w.second, "chain " + nameTok.text + " writes '@" +
                      w.first + "', and its stage '" + r.second +
                      "' reads it; a chain cannot drive a knob it is "
                      "driven by");
                ok = false;
                break;
            }

    if (!sawGenerator && !sawInput && !itemFailed)
    {
        error(nameTok.line, "chain " + nameTok.text +
              " has no generator stage and no 'input midi' -- "
              "nothing will ever flow through it");
        ok = false;
    }

    /* A start is a time the chain's generators first wake at, and a
       chain with none has nothing for it to hold back: live MIDI
       arrives when it arrives. Refused rather than ignored, because a
       line that silently does nothing is the kind a piece is then
       written around. */
    if (sawStart && !sawGenerator && !itemFailed)
    {
        error(nameTok.line, "chain " + nameTok.text +
              " sets start but has no generator stage -- a start holds "
              "generators back, and live MIDI arrives when it arrives");
        ok = false;
    }

    /* A pickup cannot be delivered before its target when the source
       only discovers that target at its onset. Keep the chain playable,
       but name the placement that needs future notes and each source
       before it that cannot provide them. */
    thcChain *c = sched->chain(chain);

    if (ok && c != NULL)
        for (size_t i = 0; i < c->stages.size(); i++)
        {
            const thcStage *consumer = c->stages[i].get();

            if (!(consumer->plugin->flags() & THC_NEEDS_AHEAD))
                continue;

            for (size_t j = 0; j < i; j++)
            {
                const thcStage *source = c->stages[j].get();

                if (!source->ticks)
                    continue;

                bool emitsAhead =
                    (source->plugin->flags() & THC_EMITS_AHEAD) != 0;
                const int ahead = source->plugin->paramIndex("ahead");

                /* A bound `ahead' is not an ahead. The value is whatever
                   the knob or the node says at the moment the generator
                   reads it, and the placement below needs the whole
                   cycle every cycle -- a lookahead that comes and goes
                   is one the piece cannot be written against. */
                const bool bound = ahead >= 0 &&
                    (source->params.knobBinding(ahead) != NULL ||
                     source->params.nodeBinding(ahead) != NULL);

                if (emitsAhead && ahead >= 0)
                    emitsAhead = !bound &&
                                 source->params.get(ahead) >= 0.5;

                if (!emitsAhead)
                {
                    std::string how;

                    if (bound)
                        how = "; its 'ahead' is bound to a value that can "
                              "change, which does not count as one";
                    else if (ahead >= 0)
                        how = "; set ahead = 1";

                    warning(consumer->line,
                            "chain '" + nameTok.text + "': stage '" +
                            consumer->name + "' (" +
                            consumer->plugin->name() + ") needs future "
                            "events, but stage '" + source->name + "' (" +
                            source->plugin->name() + ") does not emit ahead" +
                            how);
                }
            }
        }

    /* The chain's nodes, now that every name in it is known -- a wire
       may point forwards, exactly as one in a .dsp may, so nothing can
       be resolved until the body has been read to its end. */
    if (ok && c != NULL && c->nodes)
    {
        std::string why;

        if (!c->nodes->build(why))
        {
            error(nameTok.line, "chain " + nameTok.text + ": " + why);
            ok = false;
        }
    }

    return ok;
}

/* `stage lfo osc::simple { freq = 0.05; in0 = other->out; };'
 *
 * The body is a .dsp node's body, plus knobs: numbers, arrows to other
 * nodes, and `@name'. No units (a chanarg's `ms' is about a rate this
 * host is not running at, and `s' and `beats' are the transport's) and
 * no scales -- everything a node can be told is a number, and the three
 * spellings here are the three ways a piece has of naming one.
 *
 * The knob is the one thing a .dsp body cannot say, and one binding
 * namespace across both languages is why it is here: a knob means the
 * same thing on both sides of the composer/instrument boundary, and
 * leaving the nodes out of that would have made an LFO's depth the one
 * number in a piece that could not go on a slider.
 *
 * The host does the loading and the refusing: whether a category means
 * anything one sample at a time is its judgement, argued where it is
 * made. This turns the file into calls and reports what comes back
 * against the line that caused it.
 */
/* ---- arithmetic over signals -------------------------------------------
 *
 * See the declarations in thcGenFile.h. The grammar is .dsp's own
 * (thDspParser.h): this decides where an expression is, and builds what it
 * reads.
 */

/* True if the value about to be read has an operator in it.
 *
 * Looks ahead to the `;' at paren depth zero rather than trying the
 * expression grammar and backtracking: a `.gen' param may be a note list or
 * a preset name, and a parser that had to fail on those first would report
 * arithmetic errors about words that were never meant to be arithmetic.
 *
 * `->' cannot be mistaken for a minus -- the tokenizer emits it whole -- and
 * a `-' glued to a number is part of the number, so a bare `-' here is
 * always a subtraction. */
bool
thcGenLoader::aheadIsExpression (void) const
{
    /* A call and a parenthesised value carry no operator of their own --
       `clamp(abs(x), 0.2, 0.8)' is arithmetic with none in it. */
    if (pos_ < tokens_.size())
    {
        const Token &t = tokens_[pos_];

        if (t.kind == Token::PUNCT && t.text == "(")
            return true;

        if (t.kind == Token::WORD && pos_ + 1 < tokens_.size() &&
            tokens_[pos_ + 1].kind == Token::PUNCT &&
            tokens_[pos_ + 1].text == "(")
            return true;
    }

    int depth = 0;

    for (size_t i = pos_; i < tokens_.size(); i++)
    {
        const Token &t = tokens_[i];

        if (t.kind == Token::END)
            break;

        if (t.kind != Token::PUNCT)
            continue;

        if (t.text == "(")
        { depth++; continue; }

        if (t.text == ")")
        { depth--; continue; }

        if (depth == 0 && (t.text == ";" || t.text == "}"))
            break;

        if (t.text == "+" || t.text == "-" || t.text == "*" || t.text == "/" ||
            t.text == "%")
            return true;
    }

    return false;
}

thExprNode *
thcGenLoader::parseExpr (thcScheduler *sched, const char **units)
{
    /* Every .gen token starts where one of thLexString's does -- the
       adapter only ever fuses neighbors -- so the cursor maps across by
       offset, and back again at the token the expression stopped before. */
    const auto byOff = [](const thLexToken &t, size_t off)
                       { return t.off < off; };
    size_t raw = std::lower_bound(raw_.begin(), raw_.end(), peek().off,
                                  byOff) - raw_.begin();

    const int line = peek().line;
    thDspValue v;

    const bool ok = thDspExpression(raw_, raw,
        [this](int at, const std::string &msg) { error(at, msg); },
        [this, sched](int at, const std::string &name)
        {
            if (sched->knob(name) == NULL)
            {
                error(at, "'@" + name + "' is not a declared knob");
                return false;
            }

            knobsRead_.push_back(std::make_pair(name, stageReading_));
            return true;
        },
        v);

    if (!ok)
        return NULL;

    const auto byGenOff = [](const Token &t, size_t off)
                          { return t.off < off; };
    pos_ = std::lower_bound(tokens_.begin(), tokens_.end(), raw_[raw].off,
                            byGenOff) - tokens_.begin();

    /* What a .gen unit means depends on the param it lands on, so only a
       caller that knows the param may take one. */
    if (v.units && units != NULL)
        *units = v.units;
    else if (v.units)
    {
        error(line, std::string("'") + v.units + "' is not a unit this "
              "value can take");
        return NULL;
    }

    return v.expr ? v.expr : thExprConst(v.num);
}

bool
thcGenLoader::emitExpr (thcScheduler *sched, thcNodeHost *host,
                        const thExprNode *e, const std::string &base,
                        int &serial, ExprRef &out, int line)
{
    if (e == NULL || host == NULL)
        return false;

    switch (e->kind)
    {
    case thExprNode::CONST:
        out.kind = ExprRef::VALUE;
        out.value = e->value;
        return true;

    case thExprNode::NODEREF:
        out.kind = ExprRef::NODE;
        out.node = e->node;
        out.arg = e->arg;
        return true;

    case thExprNode::CHANREF:
        out.kind = ExprRef::KNOB;
        out.knob = sched->knob(e->name);

        /* parseExpr's knob hook has already refused an undeclared knob at the
           line it is written on, so this is the belt rather than the braces
           -- but a false with nothing on stderr is the one way a .gen can
           decline to load and not say why. */
        if (out.knob == NULL)
        {
            error(line, "'@" + e->name + "' is not a declared knob");
            return false;
        }

        return true;

    case thExprNode::OP:
    case thExprNode::CALL:
        break;
    }

    /* Which plugin, how many args and what they are called. thExpr answers
       it for thSynthTree's desugar too, so an operator cannot come to mean
       one node in a .dsp and another in a .gen. */
    const char *spelling;
    const char *argname[3];
    int arity;

    if (!thExprPlugin(e, spelling, arity, argname))
    {
        if (e->kind == thExprNode::OP)
            error(line, "there is no node for that operator");
        else
            error(line, "'" + e->name + "' is not a function");

        return false;
    }

    /* Children first, so the numbering reads bottom up and a subexpression's
       node exists before the node that reads it. */
    ExprRef kid[3];

    for (int i = 0; i < arity; i++)
        if (!emitExpr(sched, host, e->kids[i], base, serial, kid[i], line))
            return false;

    char suffix[24];

    snprintf(suffix, sizeof(suffix), "#%d", ++serial);

    const std::string name = base + suffix;

    std::string why;

    if (!host->addNode(name, spelling, why))
    {
        error(line, why);
        return false;
    }

    for (int i = 0; i < arity; i++)
    {
        bool ok = true;

        switch (kid[i].kind)
        {
        case ExprRef::VALUE:
            ok = host->setValue(name, argname[i], kid[i].value, why);
            break;

        case ExprRef::NODE:
            ok = host->setWire(name, argname[i], kid[i].node, kid[i].arg,
                               why);
            break;

        case ExprRef::KNOB:
            ok = host->setKnob(name, argname[i], kid[i].knob, why);
            break;
        }

        if (!ok)
        {
            error(line, why);
            return false;
        }
    }

    out.kind = ExprRef::NODE;
    out.node = name;
    out.arg = "out";

    return true;
}

bool
thcGenLoader::parseNodeStage (thcScheduler *sched, size_t chain,
                              const std::string &chainName,
                              const Token &stageName, const Token &category,
                              const Token &plugName)
{
    thcChain *c = sched->chain(chain);

    if (c == NULL)
        return false;

    if (!c->nodes)
        c->nodes.reset(sched->newNodeHost());

    std::string why;

    /* `osc::simple' is `osc/simple' on disk, which is the same mapping
       the .dsp grammar makes -- one `::' becomes one `/'. */
    if (!c->nodes->addNode(stageName.text,
                           category.text + "/" + plugName.text, why))
    {
        error(category.line, "chain " + chainName + ", stage " +
              stageName.text + ": " + why);

        /* Step over the body rather than leaving the parser sitting on
           its `{'. One refused module should read as one refused
           module; returning here left parseChain looking at a brace it
           has no rule for, and it reported a second, wrong complaint
           about the chain before abandoning the rest of it. */
        skipStatement();

        return false;
    }

    if (!expectPunct('{'))
        return false;

    bool ok = true;

    while (true)
    {
        const Token &t = peek();

        if (t.kind == Token::PUNCT && t.text[0] == '}')
        {
            take();
            break;
        }

        if (t.kind == Token::END)
        {
            error(t.line, "stage " + stageName.text + ": unterminated body");
            return false;
        }

        if (t.kind != Token::WORD)
        {
            error(t.line, "stage " + stageName.text +
                  ": expected an arg name");
            ok = false;
            skipToNextInBlock();
            continue;
        }

        Token argName = take();

        if (!expectPunct('='))
        {
            ok = false;
            skipToNextInBlock();
            continue;
        }

        /* One expression grammar for all four shapes a node arg can take.
         *
         * `freq = 0.05', `in0 = other->out' and `in1 = @depth' come back as
         * the leaf they are and take the same three calls they always did;
         * anything with an operator in it becomes the math:: nodes it stands
         * for, in this chain's own host. See docs/GEN_FORMAT.md 5a: the file used
         * to have to write those nodes out, three lines at a time. */
        const int exprLine = peek().line;

        thExprNode *e = parseExpr(sched);

        if (e == NULL)
        {
            ok = false;
            skipToNextInBlock();
            continue;
        }

        ExprRef ref;
        int serial = 0;

        const bool built =
            emitExpr(sched, c->nodes.get(), e,
                     stageName.text + "." + argName.text, serial, ref,
                     exprLine);

        thExprFree(e);

        if (!built)
        {
            ok = false;
            skipToNextInBlock();
            continue;
        }

        bool bound = true;

        switch (ref.kind)
        {
        case ExprRef::VALUE:
            bound = c->nodes->setValue(stageName.text, argName.text,
                                       ref.value, why);
            break;

        case ExprRef::NODE:
            bound = c->nodes->setWire(stageName.text, argName.text, ref.node,
                                      ref.arg, why);
            break;

        case ExprRef::KNOB:
            /* `in1 = @depth;' -- the same knob a stage param binds and
               an instrument chanarg reads, one world further out.
               Leaving nodes out of that shared namespace would
               have made an LFO's depth the one number in a piece that
               could not go on a slider. */
            bound = c->nodes->setKnob(stageName.text, argName.text, ref.knob,
                                      why);
            break;
        }

        if (!bound)
        {
            error(exprLine, why);
            ok = false;
        }

        if (!expectPunct(';'))
        {
            ok = false;
            skipToNextInBlock();
        }
    }

    if (!expectPunct(';'))
        ok = false;

    return ok;
}

bool
thcGenLoader::parseStageBlock (thcScheduler *sched, size_t chain,
                               const std::string &chainName)
{
    const Token &n = peek();

    if (n.kind != Token::WORD)
    {
        error(n.line, "stage wants a name");
        return false;
    }

    Token stageName = take();
    const Token &c = peek();

    stageReading_ = stageName.text;

    if (c.kind != Token::WORD)
    {
        error(c.line, "stage " + stageName.text +
              " wants a category::plugin");
        return false;
    }

    Token category = take();

    if (peek().kind != Token::MODSEP)
    {
        error(peek().line, "expected '::' after '" + category.text + "'");
        return false;
    }

    take();

    if (peek().kind != Token::WORD)
    {
        error(peek().line, "expected a plugin name after '" +
              category.text + "::'");
        return false;
    }

    Token plugName = take();

    /* `stage lfo osc::simple { ... }' -- a DSP node, not a composer.
     *
     * The .dsp spelling, unchanged, which is the same call the arrow
     * makes: a person who has read a patch can read this line, and the
     * family is right there in it. docs/UNIFICATION.md sketched `dsp::sine',
     * and the sketch is worse than what it sketched -- `simple' alone
     * does not say which of the plugin directories to look in, and the
     * family is exactly what has to be judged before the module is
     * allowed to run one sample at a time. A marker that hides the thing
     * being checked is not a marker.
     *
     * Still spelled `stage', because inside a chain everything is, and
     * docs/UNIFICATION.md is emphatic that the day a `node' can appear
     * where a `stage' goes, the wrong intuitions about order and
     * lifetime come with it. What tells the two apart is the category,
     * as it always
     * was: `gen' and `xform' are the two ends of the composer ABI, and
     * anything else is a plugin family from the other world.
     *
     * What a node is *not* is part of the event flow. It neither ticks
     * nor receives; it holds a value the stages around it can read. So
     * it goes to a different host, and comes back through parseParam's
     * arrow rather than through a sink. */
    if (category.text != "gen" && category.text != "xform")
        return parseNodeStage(sched, chain, chainName, stageName,
                              category, plugName);

    std::map<std::string, thcPlugin *>::const_iterator found =
        plugins_.find(plugName.text);

    if (found == plugins_.end())
    {
        error(plugName.line, "no composer module called '" +
              plugName.text + "' is installed");
        return false;
    }

    thcPlugin *plugin = found->second;

    /* What the file asks of the plugin has to match what it exports --
       checked here, by name and line, because a generator that never
       ticks or a transformer that never receives would just be silence
       with no explanation. */
    if (category.text == "gen")
    {
        if (!plugin->hasTick())
        {
            error(plugName.line, "'" + plugName.text +
                  "' exports no tick; it cannot be a gen:: stage");
            return false;
        }
    }
    else if (category.text == "xform")
    {
        if (!plugin->hasReceive())
        {
            error(plugName.line, "'" + plugName.text +
                  "' exports no receive; it cannot be an xform:: stage");
            return false;
        }
    }
    /* Unreachable: everything that is not gen or xform went to the node
       path above, which is where an unknown family is reported -- with
       the list of families that do work, which is the more useful half
       of the answer. */

    if (!expectPunct('{'))
        return false;

    /* The category is the placement's role, not just a validation: a
       plugin exporting both entry points ticks as gen:: and only
       receives as xform::, and the scheduler has to be told which this
       is. */
    thcStage *stage = sched->addStage(chain, plugin,
                                      category.text == "gen");

    if (stage == NULL)
    {
        error(stageName.line, "'" + plugName.text +
              "' refused to create an instance");
        return false;
    }

    stage->name = stageName.text;
    stage->line = stageName.line;

    bool ok = true;

    /* A room's input and param commands find their stage by name, after
       an edit may have moved its index (wasm/web/thinkweb.cpp). */
    const auto &stages = sched->chain(chain)->stages;

    for (size_t i = 0; i + 1 < stages.size(); i++)
        if (stages[i]->name == stageName.text)
        {
            error(stageName.line, "chain " + chainName + " names stage " +
                  stageName.text + " twice");
            ok = false;
        }

    while (true)
    {
        const Token &t = peek();

        if (t.kind == Token::PUNCT && t.text[0] == '}')
        {
            take();
            break;
        }

        if (t.kind == Token::END)
        {
            error(t.line, "stage " + stageName.text + ": unterminated body");
            return false;
        }

        if (!parseParam(sched, chain, stage, stageName.text))
        {
            ok = false;

            /* Recover to the next `;' inside the block. */
            while (peek().kind != Token::END &&
                   !(peek().kind == Token::PUNCT &&
                     (peek().text[0] == ';' || peek().text[0] == '}')))
                take();

            if (peek().kind == Token::PUNCT && peek().text[0] == ';')
                take();
        }
    }

    if (!expectPunct(';'))
        ok = false;

    /* Intervals are counted in a mode's keys, and a mode with no
       intervals leaves the voice nowhere to sit: a stage that takes
       intervals has both or neither. */
    bool takesIntervals = false, hasMode = false, hasIntervals = false;

    for (int i = 0; i < plugin->paramCount(); i++)
    {
        const thcParamType type = plugin->paramInfo(i)->type;
        const bool set = *stage->params.getString(i) != '\0';

        hasMode = hasMode || (type == THC_PARAM_MODE && set);
        takesIntervals = takesIntervals || type == THC_PARAM_INTERVALS;
        hasIntervals = hasIntervals || (type == THC_PARAM_INTERVALS && set);
    }

    if (ok && takesIntervals && hasMode != hasIntervals)
    {
        error(stageName.line, "stage " + stageName.text +
              ": declare mode and intervals together");
        return false;
    }

    return ok;
}

bool
thcGenLoader::parseParam (thcScheduler *sched, size_t chainIndex,
                          thcStage *stage, const std::string &stageName)
{
    const Token &n = peek();

    if (n.kind != Token::WORD)
    {
        error(n.line, "stage " + stageName + ": expected a param name");
        return false;
    }

    Token pname = take();

    thcPlugin *plugin = stage->plugin;
    int idx = plugin->paramIndex(pname.text);

    if (idx < 0)
    {
        error(pname.line, "'" + plugin->name() +
              "' has no param called '" + pname.text + "'");
        return false;
    }

    const thcPlugin::ParamInfo *pi = plugin->paramInfo(idx);

    if (!expectPunct('='))
        return false;

    /* A phrase param names a declared phrase and is handed its spans,
       ties and all (THC_PARAM_PHRASE); its chain is held to the
       phrase's tuning, as a note set given a phrase is. */
    if (pi->type == THC_PARAM_PHRASE)
    {
        const Token ref = take();
        const ResolvedPhrase *phrase = resolvedPhrase(ref.text);

        if (ref.kind != Token::WORD || phrase == nullptr)
        {
            error(ref.line, "'" + pname.text + "' wants a declared "
                  "phrase's name");
            return false;
        }

        if (!requireChainTuning(chainIndex, phrase->tuning, ref.line))
            return false;

        // The stage keeps an entry for every slot, sounding or not.
        if (!hold(phrase->slots + phrase->notes.size(), "'" + pname.text + "'", ref.line))
            return false;

        std::ostringstream payload;

        payload.imbue(std::locale::classic());
        payload << phrase->slots;

        for (const auto &note : phrase->notes)
            payload << ' ' << note.key << ' ' << note.start << ' '
                    << note.length;

        // Keep the original triples readable by hosts without accents.
        bool firstAccent = true;
        for (const auto &note : phrase->notes)
        {
            if (note.accented)
            {
                if (firstAccent)
                    payload << " |";
                payload << ' ' << note.start;
                firstAccent = false;
            }
        }

        stage->params.setString(idx, payload.str());

        return expectPunct(';');
    }

    /* A mode names a degree scale and nothing else: a degree is a key of
       one tuning, so a literal list or a number would have no tuning to
       be read in. Every mode in a chain is of one tuning, which
       allocateChannels holds the chain's instruments to. */
    if (pi->type == THC_PARAM_INTERVALS)
    {
        const Token list = take();
        std::map<int, bool> intervals;

        if (list.kind != Token::STRING ||
            !thcParseIntervals(list.text, intervals))
        {
            error(list.line, "intervals wants a quoted list of distinct "
                  "whole numbers of keys from 1 to 127, a p after the "
                  "perfect ones: \"5 6 11p 19p\"");
            return false;
        }

        stage->params.setString(idx, list.text);

        return expectPunct(';');
    }

    if (pi->type == THC_PARAM_MODE)
    {
        const Token ref = take();
        auto mode = modes_.find(ref.text);

        if (ref.kind != Token::WORD || mode == modes_.end())
        {
            error(ref.line, "mode wants a declared degree scale");
            return false;
        }

        if (!requireChainTuning(chainIndex, mode->second.tuning, ref.line))
            return false;

        stage->params.setString(idx, mode->second.payload);

        return expectPunct(';');
    }

    /* A duration in seconds or in beats. The beats flag is stated on every
       write, not only when it is true: a param set to "4 beats" and later
       to "2 s" must stop tempo-scaling, and a flag only ever raised never
       comes down. */
    const auto setDuration = [&](double value, const std::string &unit)
    {
        stage->params.set(idx, unit == "ms" ? value / 1000.0 : value);
        stage->params.setBeats(idx, unit == "beats" || unit == "b");
    };

    /* Arithmetic, before anything else looks at the value.
     *
     * A lookahead rather than one parse for every shape, because a param's
     * value may be a note list, a preset name or an instrument set, none of
     * which an expression grammar has any business reading. So every
     * existing spelling stays on the branch it was already on, and the new
     * one engages only where an operator says so. */
    if (aheadIsExpression())
    {
        const int line = peek().line;

        if (pi->type == THC_PARAM_NOTESET || pi->type == THC_PARAM_STRING ||
            pi->type == THC_PARAM_PRESET || pi->type == THC_PARAM_INSTRSET)
        {
            error(line, "'" + pname.text +
                  "' is not numeric; arithmetic cannot drive it");
            return false;
        }

        thcChain *c = sched->chain(chainIndex);

        if (c == NULL)
        {
            error(line, "'" + pname.text + "': no chain to build this in");
            return false;
        }

        /* On demand, exactly as a `stage lfo osc::simple' would: arithmetic
           on a param *is* a dsp stage, written on the line that uses it
           rather than three lines above. A chain whose only nodes are
           these gets its host here and nowhere else. */
        if (!c->nodes)
            c->nodes.reset(sched->newNodeHost());

        const char *units = NULL;
        thExprNode *e = parseExpr(sched, &units);

        if (e == NULL)
            return false;

        /* `period = 2 * 0.5 s': a unit survives only scaling a number, so
           what came back is a number, and it is set as the same number
           written plainly with that unit would be. */
        if (units != NULL)
        {
            const double value = e->value;
            const std::string unit = units;

            thExprFree(e);

            if (unit != "s" && unit != "ms" && unit != "beats")
            {
                error(line, "'" + unit + "' is not a unit this value can "
                      "take");
                return false;
            }

            if (!pi->isDuration())
            {
                error(line, "'" + pname.text +
                      "' is not a duration; a unit means nothing here");
                return false;
            }

            setDuration(value, unit);
            return expectPunct(';');
        }

        ExprRef ref;
        int serial = 0;

        const bool built =
            emitExpr(sched, c->nodes.get(), e,
                     stageName + "." + pname.text, serial, ref, line);

        thExprFree(e);

        if (!built)
            return false;

        switch (ref.kind)
        {
        case ExprRef::VALUE:
            /* Nothing left but a number, and a number on a duration needs a
               unit -- the same rule a bare literal meets, since folding is
               what makes this one a bare literal. An expression with a
               signal in it carries no unit and is not asked for one, which
               is what a knob and a node on a duration have always done. */
            if (pi->isDuration())
            {
                error(line, "'" + pname.text +
                      "' is a duration; write a unit (s, ms or beats)");
                return false;
            }

            stage->params.set(idx, ref.value);
            break;

        case ExprRef::KNOB:
            sched->bindKnob(stage, idx, ref.knob);
            break;

        case ExprRef::NODE:
        {
            /* Parked like any other `node->arg' on a param: the host cannot
               resolve the name until the chain has been read to its end. */
            PendingNodeBind b;

            b.chain = chainIndex;
            b.stage = stage;
            b.param = idx;
            b.node  = ref.node;
            b.arg   = ref.arg;
            b.line  = line;

            pendingNodeBinds_.push_back(b);
            break;
        }
        }

        return expectPunct(';');
    }

    const Token &v = peek();

    if (v.kind == Token::NUMBER)
    {
        Token num = take();

        /* A unit is a WORD sitting right after the number. */
        std::string unit;

        if (peek().kind == Token::WORD &&
            (peek().text == "s" || peek().text == "ms" ||
             peek().text == "beats" || peek().text == "b"))
            unit = take().text;

        if (pi->isDuration())
        {
            /* The unit decides the clock, so its absence decides
               nothing -- which is exactly why it is an error. */
            if (unit.empty())
            {
                error(num.line, "'" + pname.text +
                      "' is a duration; write a unit (s, ms or beats)");
                return false;
            }

            setDuration(num.num, unit);
        }
        else
        {
            if (!unit.empty())
            {
                error(num.line, "'" + pname.text +
                      "' is not a duration; a unit means nothing here");
                return false;
            }

            if (pi->type == THC_PARAM_NOTESET)
            {
                error(num.line, "'" + pname.text +
                      "' wants notes, not a bare number");
                return false;
            }

            if (pi->type == THC_PARAM_PRESET)
            {
                error(num.line, "'" + pname.text +
                      "' wants a preset name, not a number");
                return false;
            }

            if (pi->type == THC_PARAM_INSTRSET)
            {
                error(num.line, "'" + pname.text +
                      "' wants instrument names, not a number");
                return false;
            }

            stage->params.set(idx, num.num);
        }

        return expectPunct(';');
    }

    if (v.kind == Token::KNOB)
    {
        Token knobTok = take();
        thArg *knob = sched->knob(knobTok.text);

        if (knob == NULL)
        {
            error(knobTok.line, "'@" + knobTok.text +
                  "' is not a declared knob");
            return false;
        }

        if (pi->type == THC_PARAM_NOTESET || pi->type == THC_PARAM_STRING ||
            pi->type == THC_PARAM_PRESET || pi->type == THC_PARAM_INSTRSET)
        {
            error(knobTok.line, "'" + pname.text +
                  "' is not numeric; a knob cannot drive it");
            return false;
        }

        sched->bindKnob(stage, idx, knob);
        knobsRead_.push_back(std::make_pair(knobTok.text, stageName));

        return expectPunct(';');
    }

    if (v.kind == Token::STRING)
    {
        Token str = take();

        if (pi->type == THC_PARAM_NOTESET)
        {
            std::vector<int> resolved;
            std::string bad;

            if (!thParseNoteList(str.text, resolved, bad))
            {
                error(str.line, "'" + pname.text + "': bad note name '" +
                      bad + "'");
                return false;
            }

            stage->params.setString(idx, noteListToString(resolved));
        }
        else if (pi->type == THC_PARAM_NOTE)
        {
            std::vector<int> resolved;
            std::string bad;

            if (!thParseNoteList(str.text, resolved, bad) ||
                resolved.size() != 1)
            {
                error(str.line, "'" + pname.text + "' wants one note name");
                return false;
            }

            /* One pitch, and a rest is not one: a `.' here would set the
               param to -1 and a plugin would read a note below the bottom
               of the keyboard. Said in its own words rather than folded
               into "wants one note name", because a `.' is good spelling
               in every note *list* in the file and being told it is not a
               note name would read as a lie. */
            if (resolved[0] < 0)
            {
                error(str.line, "'" + pname.text + "' wants a note, and a "
                      "rest is not one");
                return false;
            }

            stage->params.set(idx, resolved[0]);
        }
        else if (pi->type == THC_PARAM_STRING)
            stage->params.setString(idx, str.text);
        else if (pi->type == THC_PARAM_PRESET)
        {
            /* No quoted literal, unlike a NOTESET. A one-off pitch pool
               is a reasonable thing to write inline; a one-off timbre
               vector spelled as text is a preset that cannot be morphed
               towards, bred from or saved under a name, which is the
               whole reason the noun exists. Say so rather than accept
               it. */
            error(str.line, "'" + pname.text +
                  "' wants a preset name; declare it with `preset'");
            return false;
        }
        else if (pi->type == THC_PARAM_INSTRSET)
        {
            /* `instruments = "voice,bell,glass";' -- the list form. A
               bare word above names one; this names several, and it is
               quoted for the flat reason that `,' is not punctuation
               this language has. Every name is checked here, so a
               composer receives a list it can trust and a typo is an
               error against the line that made it rather than a swap
               that silently does nothing a minute in. */
            std::string list;
            std::string one;

            for (size_t i = 0; i <= str.text.size(); i++)
            {
                const char ch = i < str.text.size() ? str.text[i] : ',';

                /* Newlines and returns separate too. A quoted string can
                   hold one, and a name with a \r stuck to it is a name
                   nothing declares -- an error about a typo the author
                   cannot see. */
                if (ch != ',' && ch != ' ' && ch != '\t' &&
                    ch != '\n' && ch != '\r')
                {
                    one += ch;
                    continue;
                }

                if (one.empty())
                    continue;

                if (instruments_.find(one) == instruments_.end())
                {
                    if (!failedInstruments_.count(one))
                        error(str.line, "no instrument called '" + one +
                              "' has been declared");
                    return false;
                }

                /* Twice in the list is a typo. It is not harmful --
                   the swap service answers a swap to what is already
                   there by doing nothing -- but a round-robin that
                   dwells two turns on one instrument is not what
                   anybody wrote down. */
                if (("," + list + ",").find("," + one + ",") !=
                    std::string::npos)
                {
                    error(str.line, "'" + one + "' is named twice");
                    return false;
                }

                if (!list.empty())
                    list += ",";

                list += one;
                one.clear();
            }

            if (list.empty())
            {
                error(str.line, "'" + pname.text + "' names no instruments");
                return false;
            }

            stage->params.setString(idx, list);
        }
        else
        {
            error(str.line, "'" + pname.text +
                  "' is numeric; a string means nothing here");
            return false;
        }

        return expectPunct(';');
    }

    if (v.kind == Token::WORD)
    {
        /* A bare word as a value names a declared object: a scale for a
           note set, a preset for a chanarg vector. Which one is decided
           by the param, not by the word, so a typo is reported against
           the kind of thing the plugin actually asked for. */
        Token ref = take();

        /* Unless an arrow follows it, in which case it names a node.
           `step = lfo->out' -- the composer-world ARG_NODE, which the
           v2 format refused to invent a syntax for until there were
           nodes with defined evaluation semantics to bind. There are
           now, and the syntax was never going to be anything but the
           one .dsp already uses. */
        if (peek().kind == Token::PUNCT && peek().text == "->")
        {
            take();

            if (peek().kind != Token::WORD)
            {
                error(peek().line, "expected an arg name after '" +
                      ref.text + "->'");
                return false;
            }

            Token fromArg = take();

            if (pi->type == THC_PARAM_NOTESET ||
                pi->type == THC_PARAM_STRING ||
                pi->type == THC_PARAM_PRESET ||
                pi->type == THC_PARAM_INSTRSET)
            {
                error(ref.line, "'" + pname.text +
                      "' is not numeric; a node cannot drive it");
                return false;
            }

            /* Parked: the host cannot resolve the name until the chain
               has been read to its end. */
            PendingNodeBind b;

            b.chain = chainIndex;
            b.stage = stage;
            b.param = idx;
            b.node  = ref.text;
            b.arg   = fromArg.text;
            b.line  = ref.line;

            pendingNodeBinds_.push_back(b);

            return expectPunct(';');
        }

        if (pi->type == THC_PARAM_PRESET)
        {
            std::map<std::string, Preset>::const_iterator p =
                presets_.find(ref.text);

            if (p == presets_.end())
            {
                error(ref.line, "no preset called '" + ref.text +
                      "' has been declared");
                return false;
            }

            stage->params.setString(idx, presetToString(p->second));

            return expectPunct(';');
        }

        /* `instruments = voice;' -- one of the piece's own, named the
           way a scale or a preset is. The quoted form below is how more
           than one is written; this is the same identifier-or-literal
           bargain a note set already offers, for the same reason. */
        if (pi->type == THC_PARAM_INSTRSET)
        {
            if (instruments_.find(ref.text) == instruments_.end())
            {
                if (!failedInstruments_.count(ref.text))
                    error(ref.line, "no instrument called '" + ref.text +
                          "' has been declared");
                return false;
            }

            stage->params.setString(idx, ref.text);

            return expectPunct(';');
        }

        if (pi->type != THC_PARAM_NOTESET)
        {
            error(ref.line, "'" + pname.text +
                  "' cannot take a scale; it is not a note set");
            return false;
        }

        if (const auto *phrase = resolvedPhrase(ref.text))
        {
            if (phrase->hasTies)
            {
                error(ref.line, "phrase '" + ref.text + "' has ties; play "
                      "it with gen::phrase");
                return false;
            }

            if (!requireChainTuning(chainIndex, phrase->tuning, ref.line))
                return false;
        }

        std::map<std::string, std::vector<int> >::const_iterator s =
            scales_.find(ref.text);

        if (s == scales_.end())
        {
            error(ref.line, "no scale called '" + ref.text +
                  "' has been declared");
            return false;
        }

        if (!hold(s->second.size(), "'" + pname.text + "'", ref.line))
            return false;

        stage->params.setString(idx, noteListToString(s->second));

        return expectPunct(';');
    }

    error(v.line, "stage " + stageName + ": '" + pname.text +
          "' has no value");
    return false;
}

/* The first tuning a chain's modes or phrases name is the one the rest,
   and every instrument it plays, are held to. */
bool
thcGenLoader::requireChainTuning (size_t chain, const std::string &tuning,
                                  int line)
{
    // A phrase in a plain scale is of no tuning: keys, as a note list is.
    if (tuning.empty())
        return true;

    auto entry = chainTunings_.emplace(chain, tuning);

    if (entry.first->second == tuning)
        return true;

    error(line, "degree stages in a chain require the same tuning");
    return false;
}

bool
thcGenLoader::parseSinkBlock (thcScheduler *sched, size_t chain)
{
    if (!expectPunct('{'))
        return false;

    int channel = -1;
    std::string chanarg;
    std::string instrument;
    int instrumentLine = 0;
    thArg *knob = NULL;
    int knobLine = 0;

    while (true)
    {
        const Token &t = peek();

        if (t.kind == Token::PUNCT && t.text[0] == '}')
        {
            take();
            break;
        }

        if (t.kind == Token::END)
        {
            error(t.line, "unterminated sink");
            return false;
        }

        if (t.kind != Token::WORD ||
            (t.text != "channel" && t.text != "chanarg" &&
             t.text != "instrument" && t.text != "knob"))
        {
            error(t.line, "a sink says 'instrument = name' or "
                  "'channel = N', and optionally 'chanarg = \"name\"' "
                  "or 'chanarg = \"*\"'; or 'knob = @name'");
            return false;
        }

        Token key = take();

        if (!expectPunct('='))
            return false;

        if (key.text == "knob")
        {
            const Token &v = peek();

            if (v.kind != Token::KNOB)
            {
                error(v.line, "knob wants a declared knob, '@name'");
                return false;
            }

            Token ref = take();

            knob = sched->knob(ref.text);
            knobLine = ref.line;

            if (knob == NULL)
            {
                error(ref.line, "'@" + ref.text + "' is not a declared knob");
                return false;
            }

            knobsWritten_.push_back(std::make_pair(ref.text, ref.line));
        }
        else if (key.text == "instrument")
        {
            const Token &v = peek();

            if (v.kind != Token::WORD)
            {
                error(v.line, "instrument wants the name of a declared "
                      "instrument");
                return false;
            }

            Token ref = take();

            if (instruments_.find(ref.text) == instruments_.end())
            {
                if (!failedInstruments_.count(ref.text))
                    error(ref.line, "no instrument called '" + ref.text +
                          "' has been declared");
                return false;
            }

            instrument = ref.text;
            instrumentLine = ref.line;
        }
        else if (key.text == "channel")
        {
            const Token &v = peek();

            if (v.kind != Token::NUMBER)
            {
                error(v.line, "channel wants a number");
                return false;
            }

            Token num = take();

            /* Counted from 1, the way every other place a person sees a
               channel in this program spells one: the main window's patch
               tabs and the Keyboard window's spinner have always counted
               from one, and so does every sequencer anyone has used. The
               wire and the engine count from zero, and the conversion
               belongs here, at the file boundary, exactly as the
               note-name parser does.
             *
               `channel = 0' was the whole of the old range's bottom and
               is now an error rather than channel 1, which is the one
               case where a file written for the old numbering can be
               told apart from one written for this. It says so. */
            const std::string range = "1-" + std::to_string(channelLimit_);

            if (num.num == 0)
            {
                error(num.line, "channel is " + range + " now, counting the "
                      "way the patch tabs do; there is no channel 0");
                return false;
            }

            if (num.num < 1 || num.num > channelLimit_ ||
                num.num != (double)(int)num.num)
            {
                error(num.line, "channel is a whole number, " + range);
                return false;
            }

            channel = (int)num.num - 1;
        }
        else
        {
            const Token &v = peek();

            if (v.kind != Token::STRING)
            {
                error(v.line, "chanarg wants a quoted name");
                return false;
            }

            Token argTok = take();

            chanarg = argTok.text;

            /* `*', an identifier, or an identifier behind the `fx.'
               that names the channel's effect rather than its
               instrument. A chanarg is declared in a .dsp as `@name', so
               anything that could not be written there cannot be
               delivered to either -- and a sink pointed at "cut off"
               would otherwise fail silently at delivery time, which is a
               long way from the typo.
             *
               The prefix is TH_EFFECT_PREFIX, the same spelling a
               .patch line and a MIDI binding use, and the same one an
               `effect' block's values are already stored under. It is
               the only punctuation allowed in here: `fx.' is something
               the engine puts in front of a name rather than part of
               one, which is why stripping it and checking what is left
               is the whole rule.
             *
               `fx.*' is not a form. A `*' sink keeps whatever name the
               event arrived with -- see thcSink::namesItsOwn -- so there
               is no name here for the prefix to go in front of, and a
               composer that wants to reach an effect writes the prefix
               on the event. */
            const size_t plen = strlen(TH_EFFECT_PREFIX);
            const bool prefixed =
                chanarg.compare(0, plen, TH_EFFECT_PREFIX) == 0;
            const std::string bare =
                prefixed ? chanarg.substr(plen) : chanarg;

            bool ok = chanarg == "*";

            if (!ok && !bare.empty() &&
                ((bare[0] >= 'a' && bare[0] <= 'z') ||
                 (bare[0] >= 'A' && bare[0] <= 'Z')))
            {
                ok = true;

                for (size_t i = 1; i < bare.size(); i++)
                {
                    const char c = bare[i];

                    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                          (c >= '0' && c <= '9') || c == '_'))
                        ok = false;
                }
            }

            if (!ok)
            {
                error(argTok.line, "'" + chanarg + "' is not a chanarg name; "
                      "write the name a patch declares, \"" +
                      TH_EFFECT_PREFIX + "\" and the name its effect "
                      "declares, or \"*\" to let each event name its own");
                return false;
            }
        }

        if (!expectPunct(';'))
            return false;
    }

    /* A knob is the piece's, so a sink that writes one has no channel
       and no chanarg to go with it: those would be a second target, and
       a sink has one. */
    if (knob != NULL)
    {
        if (!instrument.empty() || channel >= 0 || !chanarg.empty())
        {
            error(knobLine, "a knob sink names the knob and nothing else; "
                  "an instrument, a channel or a chanarg is a second sink");
            return false;
        }

        sched->addKnobSink(chain, knob);
        return expectPunct(';');
    }

    if (!instrument.empty() && channel >= 0)
    {
        /* The two spellings answer the same question, so a sink using
           both is a sink whose author changed their mind halfway and
           left the other half in. Guessing which half is current is not
           this loader's job. */
        error(instrumentLine, "sink names both an instrument and a "
              "channel; it is one or the other");
        return false;
    }

    if (instrument.empty() && channel < 0)
    {
        /* -1 is "never set", which the range check above makes
           unreachable any other way. */
        error(peek().line, "sink has no instrument and no channel");
        return false;
    }

    /* An instrument sink's channel is not known yet -- see
       allocateChannels for why it cannot be. The sink goes in with a
       number that could not be mistaken for a real one, and the second
       pass fills it. */
    sched->addSink(chain, instrument.empty() ? channel : -1, chanarg);

    if (instrument.empty())
        claimedChannels_.push_back(channel);
    else
    {
        thcChain *c = sched->chain(chain);
        PendingSink p;

        p.chain      = chain;
        p.sink       = c != NULL && !c->sinks.empty() ? c->sinks.size() - 1 : 0;
        p.instrument = instrument;
        p.line       = instrumentLine;

        pendingSinks_.push_back(p);
    }

    return expectPunct(';');
}

/* Every `param = node->arg' on a composer stage, resolved against the
 * chain's built node host.
 *
 * After the parse, like the channel allocation above it and for a
 * related reason: the host cannot answer what a node's output arg is
 * until its tree is built, and its tree cannot be built until the chain
 * has been read. What is resolved is a *pointer* to the output buffer,
 * which the param store then reads at the moment the composer asks --
 * so the value a stage sees is the value the node holds now, not the
 * one it held when the file loaded.
 */
void
thcGenLoader::bindNodes (thcScheduler *sched)
{
    for (size_t i = 0; i < pendingNodeBinds_.size(); i++)
    {
        const PendingNodeBind &b = pendingNodeBinds_[i];
        thcChain *c = sched->chain(b.chain);

        if (c == NULL || b.stage == NULL)
            continue;

        if (!c->nodes)
        {
            error(b.line, "'" + b.node + "->" + b.arg + "': this chain has "
                  "no dsp stages in it");
            continue;
        }

        std::string why;
        thArg *out = c->nodes->output(b.node, b.arg, why);

        if (out == NULL)
        {
            error(b.line, why);
            continue;
        }

        b.stage->params.bindNode(b.param, out);

        /* Announced, for the reason thcScheduler::bindKnob announces a
           knob: a stage is created before it is bound, so a module that
           caches its params never heard that this one now reads a node
           and went on running against the registered default. Unlike a
           knob there is no later signal to fall back on -- a node's
           output is read, not pushed -- so this notification is the
           only one the module will get about the binding existing. */
        b.stage->params.notifyChanged(b.param);
    }
}

/* ---- channels ---------------------------------------------------------- */

/* Every instrument gets a channel, and every sink that named one gets
 * the number.
 *
 * Three facts decide the shape of this. An instrument's channel is an
 * implementation detail the author never sees, so any assignment will do
 * as long as it is the *same* one every time the file is read -- a piece
 * whose instruments landed somewhere different on each load would break
 * every patch tab, every saved mixer setting and the piano roll's
 * per-channel colors, all at once. `channel = N' is still in the
 * language for driving a patch this piece does not own, so a number a
 * sink claimed outright must not be handed to an instrument underneath
 * it. And a channel that already has somebody else's patch on it is not
 * free either -- opening a piece must not quietly replace an instrument
 * the person loaded by hand, which only the host can answer and which
 * thcScheduler::channelTaken is how it does.
 *
 * Hence: lowest free channel, instruments in declaration order, claimed
 * and occupied numbers skipped. Deterministic given the same rack, and
 * it puts the first instrument on channel 1 where a person looking for
 * it would look first.
 */
bool
thcGenLoader::allocateChannels (thcScheduler *sched)
{
    std::vector<bool> taken(channelLimit_);

    for (int i = 0; i < channelLimit_; i++)
        taken[i] = sched->channelTaken(i);

    for (size_t i = 0; i < claimedChannels_.size(); i++)
        if (claimedChannels_[i] >= 0 && claimedChannels_[i] < channelLimit_)
            taken[claimedChannels_[i]] = true;

    for (size_t i = 0; i < sched->instruments().size(); i++)
    {
        thcInstrument *inst = sched->instrument(i);
        int at = -1;

        for (int c = 0; c < channelLimit_ && at < 0; c++)
            if (!taken[c])
                at = c;

        if (at < 0)
        {
            error(i < instrumentLines_.size() ? instrumentLines_[i] : 0,
                  "there is no free channel left for instrument '" +
                  inst->name + "'; " + std::to_string(channelLimit_) +
                  " is all there are");
            return false;
        }

        taken[at] = true;
        inst->channel = at;
    }

    /* And the effects that named a side: the same turn from a name into a
       number the sinks below get, and it has to happen here for the same
       reason -- the instrument being listened to may be the one that has
       just been given a channel.

       The name was checked against the declared instruments when it was
       read, so a miss here is this loader having a bug rather than the file
       having an error. */
    for (size_t i = 0; i < sched->instruments().size(); i++)
    {
        thcInstrument *inst = sched->instrument(i);

        if (inst == NULL || inst->side.empty())
            continue;

        const std::map<std::string, size_t>::const_iterator at =
            instruments_.find(inst->side);
        const thcInstrument *of =
            at != instruments_.end() ? sched->instrument(at->second) : NULL;

        if (of == NULL)
            continue;

        inst->sideChannel = of->channel;
    }

    /* An instrument a stage of a moded chain can swap in -- gen::swap's
       list -- plays that chain's keys as surely as its sink does, so it
       is held to the same tuning. */
    for (const auto &required : chainTunings_)
    {
        const thcChain *c = sched->chain(required.first);

        for (size_t k = 0; c != NULL && k < c->stages.size(); k++)
        {
            const thcStage *st = c->stages[k].get();

            for (int i = 0; i < st->plugin->paramCount(); i++)
            {
                if (st->plugin->paramInfo(i)->type != THC_PARAM_INSTRSET)
                    continue;

                std::istringstream list(st->params.getString(i));
                std::string name;

                while (std::getline(list, name, ','))
                {
                    auto at = instruments_.find(name);
                    const thcInstrument *inst = at == instruments_.end()
                        ? NULL : sched->instrument(at->second);

                    if (inst != NULL &&
                        inst->tuningText.name != required.second)
                    {
                        error(st->line, "degree mode requires instrument "
                              "tuning '" + required.second + "', and '" +
                              name + "' can be swapped in without it");
                        return false;
                    }
                }
            }
        }
    }

    for (size_t i = 0; i < pendingSinks_.size(); i++)
    {
        const PendingSink &p = pendingSinks_[i];
        const thcInstrument *inst = sched->instrument(p.instrument);
        thcChain *c = sched->chain(p.chain);

        /* Both were checked when they were read; if either is gone now
           the loader has a bug rather than the file having an error. */
        if (inst == NULL || c == NULL || p.sink >= c->sinks.size())
            continue;

        auto required = chainTunings_.find(p.chain);

        if (required != chainTunings_.end() &&
            !c->sinks[p.sink].isChanarg() &&
            inst->tuningText.name != required->second)
        {
            error(p.line, "degree mode requires instrument tuning '" +
                  required->second + "'");
            return false;
        }

        c->sinks[p.sink].channel = inst->channel;
    }

    return true;
}
