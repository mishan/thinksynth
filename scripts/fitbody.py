#!/usr/bin/env python3
"""fitbody -- filt::body's modal tables, fitted to recorded instruments.

    scripts/fitbody.py -b build-native [--member violin] [--cache DIR]

For each member, downloads the University of Iowa Musical Instrument
Samples' bowed notes (2012 sets, arco, mono, pp, mf and ff, every string;
recorded in an anechoic chamber with an omni microphone five feet off),
renders the same notes through the member's patch with its body taken
out, and fits the body's modes to what the recordings have that the bare
string does not. It prints each fitted table as body.cpp holds it, and the
log-spectral distance from the recordings of the bare string, the table in
plugins/filt/body.cpp, and the fitted one.

A measuring tool, not a gate: the recordings are a download of a few
hundred megabytes, kept in --cache (default build-fit/cache, under the
build trees .gitignore keeps out), and nothing in ctest calls this.

THE IMPRINT. A bowed string's harmonics pass through the body at their own
frequencies, so a note's harmonic k in a recording, over the same harmonic
of the bare string at the same note and dynamic, is the body's response
at k f0 plus how this player's bow differs from osc::bow. The vibrato
sweeps each harmonic across the response, so every frame of a note is a
sample of it at a slightly different frequency. Every note of every string
and dynamic samples one response at its own harmonics; what they share is
the body, and the rest -- a stroke brighter here, a note louder there --
is fitted out as a level per note. Each frame is taken against its own
total, from the frames within 10 dB of the note's loudest, so a swell or
the ring after the bow does not put one harmonic at several levels; and a
harmonic only where it stands 12 dB over the noise between harmonics and
within 60 dB of its frame's loudest.

THE FIT. The body is an LTI filter after the string, so a table's response
is computed, not rendered: each mode as the coupled-form kernel in modal.h
runs it, summed complex, then the radiation high-pass twice. The distance
is the weighted RMS, in dB, of recording minus string minus body minus the
note's level and slope over octaves, with each third of an octave weighted
alike, so the harmonics' crowding up high does not outvote the low modes.
The slope goes with the level because the recordings are darker or
brighter than osc::bow by an amount that is the bow's, not the body's;
the fitted table keeps the current one's slope instead. The four signature
modes stay where the literature puts them, at their Q, their gains free
within SIGNATURE_DB against the modes above; those move freely, over B1+.
What else the patches are held to, a fit to the recordings alone loses,
so each costs dB where it is lost, each worked out as the plugin would
make it: each signature mode ringing as plainly over its neighbors as now
and the makers as far apart (statecheck), no peak more than CREST_DB
higher over the mean than now (a full-scale square stays bounded), the
middle note's upper harmonics passed as well as now against its lowest
two (a heavier bow is louder), a section of four makers as loud as the
table's one, and a pluck at its loudest within PLUCK_MS (mpecheck). Separable CMA-ES, in octaves for
frequency and Q and dB for gain, starts from the current table; a mode the
fit leaves doing nothing is dropped, so the plugin costs no more.
"Any curve at all" is the distance of the best response there could be,
free every 1/24 octave: what is left there is how the notes differ from
each other, which no body answers for.

LEVEL. The fitted gains are scaled so the body passes the bare string's
mf notes at the power the current table does: a patch stays as loud.

--rendered also renders each note through the shipping patch, with whatever
filt::body the build holds, and scores that against the recordings: run it
before and after putting a fitted table in, as the check that the computed
response is the plugin's.
"""

import argparse
import functools
import hashlib
import html
import math
import os
import re
import shutil
import subprocess
import sys
import urllib.error
import urllib.parse
import urllib.request
import wave

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
TOP = os.path.dirname(HERE)
SITE = "https://theremin.music.uiowa.edu/"
RATE = 44100
# Raised whenever measure() would read the recordings differently, so an
# imprint cached by an older scheme is measured again rather than loaded.
IMPRINT_VERSION = 2

# Each member: its Iowa page, its patch, its table's name in body.cpp, its
# middle note, Hz, as its pizzicato patch has it, and where its bridge hill
# is against a violin's.
MEMBERS = {
    "violin": ("MISviolin2012.html", "violin.dsp", "violin", 440.0, 1.0),
    "viola": ("MISviola2012.html", "viola.dsp", "viola", 293.66, 0.84),
    "cello": ("MIScello2012.html", "cello.dsp", "cello", 146.83, 0.44),
    "bass": ("MISdoublebass2012.html", "contrabass.dsp", "bass", 73.42, 0.28),
}

# Each member's lowest and highest note in the recordings, MIDI.
PLAYABLE = {"violin": (55, 100), "viola": (48, 93), "cello": (36, 81), "bass": (24, 67)}

# body.cpp's makers, and the four section players' sizes in bowed.dspt.
MAKER_LOW, MAKER_HIGH, MAKER_DB = 0.04, 0.12, 6.0
SECTION = ((1, 1.0), (2, 0.97), (3, 1.03), (4, 0.99))

# The velocity a patch is played at for each of the recordings' dynamics.
VELOCITY = {"pp": 24, "mf": 72, "ff": 120}

NOTE_RE = re.compile(r"([A-G])(b?)(\d)")
SEMIS = {"C": 0, "D": 2, "E": 4, "F": 5, "G": 7, "A": 9, "B": 11}
SHARPS = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]

HIGHEST_HZ = 10000.0
NOISE_MARGIN_DB = 12.0
RANGE_DB = 60.0
SWELL_DB = 10.0
# Sharper than this, a mode is one instrument's, not its member's; broader,
# and a maker moving it a few percent moves nothing, so every maker's
# instrument is the same one.
QMAX = 40.0
QMIN = 4.0
# body.cpp's BODY_SIGNATURE: the modes the literature places, which stay put.
SIGNATURE = 4
# How far one signature mode moves against the others, in dB. Further, and
# it is no longer that mode: A0 fitted away, or the corpus bend a radiator,
# which the literature says it is not.
SIGNATURE_DB = 6.0
UNHEARD_DB = 0.01
# dB of cost for each dB per octave the fitted table is brighter or darker
# than the current one.
TILT_WEIGHT = 10.0
# How much peakier than the current table a fitted one may be, dB: more,
# and a full-scale square rings far past full scale on its peak.
CREST_DB = 3.0
# How far from one player's level a section may be, dB, and how late a
# pluck may be loudest, ms: under mpecheck's 1.5 dB and 10 ms.
SECTION_DB = 1.0
# How far apart makers must stay, dB, as statecheck reads them: over its 3.
SPREAD_DB = 3.5
PLUCK_MS = 9.0
BINS_PER_OCTAVE = 96


def midi_of(name):
    m = NOTE_RE.fullmatch(name)
    return 12 * (int(m.group(3)) + 1) + SEMIS[m.group(1)] - (1 if m.group(2) else 0)


def name_of(midi):
    return f"{SHARPS[midi % 12]}{midi // 12 - 1}"


def hz_of(midi):
    return 440.0 * 2 ** ((midi - 69) / 12)


# ---------------------------------------------------------------- recordings

def fetch(url, path):
    if not os.path.exists(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        print(f"  fetching {url}", file=sys.stderr)
        with urllib.request.urlopen(url, timeout=120) as r, open(path + ".part", "wb") as f:
            shutil.copyfileobj(r, f)
        os.replace(path + ".part", path)
    return path


def read_wav(path):
    with wave.open(path) as w:
        n, ch, width, rate = w.getnframes(), w.getnchannels(), w.getsampwidth(), w.getframerate()
        raw = w.readframes(n)
    assert width == 2 and rate == RATE, path
    x = np.frombuffer(raw, dtype="<i2").astype(np.float64) / 32768.0
    return x.reshape(-1, ch).mean(axis=1)


def recordings(member, cache):
    """Each arco file of `member': its path as 44.1 kHz WAV, dynamic,
    and the lowest and highest note its name gives."""
    page = fetch(SITE + MEMBERS[member][0], os.path.join(cache, "pages", MEMBERS[member][0]))
    with open(page, encoding="latin-1") as f:
        hrefs = re.findall(r'href="(sound files/[^"]*\.arco\.[^"]*\.mono\.aif)"', f.read())
    out = []
    for href in dict.fromkeys(html.unescape(h) for h in hrefs):
        base = os.path.basename(href)
        tokens = base.split(".")
        dyn = next((t for t in tokens if t in VELOCITY), None)
        notes = NOTE_RE.findall(tokens[-3])
        # A name with a stray character in it is a link the site does not serve.
        if dyn is None or not re.fullmatch(r"[\w.]+", base) or not notes:
            continue
        lo = midi_of("".join(notes[0]))
        hi = midi_of("".join(notes[-1]))
        try:
            aif = fetch(SITE + urllib.parse.quote(href), os.path.join(cache, member, base))
        except urllib.error.HTTPError as e:
            # Only a file the site does not have: anything else would leave
            # a hole in the imprint, which is cached and never retried.
            if e.code != 404:
                raise
            print(f"  skipping {base}: {e}", file=sys.stderr)
            continue
        wav = aif[:-4] + ".wav"
        if not os.path.exists(wav):
            subprocess.run(["ffmpeg", "-loglevel", "error", "-y", "-i", aif, "-ac", "1",
                            "-ar", str(RATE), "-c:a", "pcm_s16le", wav], check=True)
        out.append((wav, dyn, lo, hi))
    return out


def segments(x):
    """The notes of a chromatic file: runs over a threshold, as (start, end)
    sample pairs, shorter gaps bridged and shorter runs dropped."""
    hop = RATE // 100
    frames = len(x) // hop
    db = 10 * np.log10(np.mean(x[: frames * hop].reshape(frames, hop) ** 2, axis=1) + 1e-12)
    floor = np.percentile(db, 10)
    on = db > max(db.max() - 40, floor + 20)
    runs, start = [], None
    for i, v in enumerate(np.append(on, False)):
        if v and start is None:
            start = i
        elif not v and start is not None:
            if runs and start - runs[-1][1] < 15:
                runs[-1] = (runs[-1][0], i)
            else:
                runs.append((start, i))
            start = None
    return [(a * hop, b * hop) for a, b in runs if b - a >= 50]


def pitch(x, lo, hi):
    """The note near [lo, hi] that `x' holds: the f0 whose harmonics
    hold the most of its power, or an octave, a twelfth or two octaves
    over it that holds nearly as much: a note's f0 / 2 holds all of it
    too."""
    n = 8192
    win = np.hanning(n)
    frames = [x[s:s + n] * win for s in range(0, len(x) - n, n // 2)]
    if not frames:
        return None
    power = np.mean([np.abs(np.fft.rfft(f)) ** 2 for f in frames], axis=0)
    # Only from just under the lowest note the name allows: under it is
    # the room's rumble, which outweighs a pp note on a low string.
    bottom = int(hz_of(lo - 1) * 0.97 * n / RATE)
    top = int(5000 * n / RATE)
    power[:bottom] = 0
    total = power[:top].sum()
    cands = np.arange((lo - 4) * 20, (hi + 4) * 20 + 1) / 20
    held_by = []
    for m in cands:
        f0 = hz_of(m)
        k = np.arange(1, int(5000 / f0) + 1)
        c = k * f0 * n / RATE
        w = np.maximum(c * (2 ** (30 / 1200) - 1), 1.5)
        mask = np.zeros(top, dtype=bool)
        for a, b in zip(np.floor(c - w).astype(int), np.ceil(c + w).astype(int)):
            mask[max(a, 0):min(b + 1, top)] = True
        held_by.append(power[:top][mask].sum() / total)
    held_by = np.array(held_by)
    best = int(np.argmax(held_by))
    m = cands[best]
    for up in (12, 19, 24):
        near = np.abs(cands - (cands[best] + up)) <= 0.5
        if near.any() and held_by[near].max() >= 0.9 * held_by[best]:
            m = cands[near][np.argmax(held_by[near])]
    return int(round(m))


def notes_of(x, lo, hi, playable):
    """Each held note of a chromatic file and its MIDI note. A file with as
    many notes as its name says is the scale, in order, where the detector
    agrees; otherwise each note is what the detector hears."""
    held_parts = [held(x, a, b) for a, b in segments(x)]
    heard = [pitch(p, lo, hi) if p is not None else None for p in held_parts]
    if len(held_parts) == hi - lo + 1:
        named = list(range(lo, hi + 1))
    else:
        named = heard
    # A note heard outside the name's range is a file the name is wrong
    # about, as some on the site are. Most of the viola's are an octave
    # over what they hold, which the detector, looking near the name,
    # hears as the name: those are taken an octave down.
    out = []
    for p, m, h in zip(held_parts, named, heard):
        if p is not None and m is not None and h == m and lo - 1 <= m <= hi + 1:
            if octave_under(p, hz_of(m)):
                under = pitch(p, m - 13, m - 11)
                m = under if under is not None and 11 <= m - under <= 13 else None
            if m is not None and playable[0] <= m <= playable[1]:
                out.append((p, m))
    return out


def octave_under(x, f0):
    """Whether `x' holds the note an octave under f0: its power halfway
    between f0's harmonics within 10 dB of its power on them."""
    n = 8192
    frames = [x[s:s + n] * np.hanning(n) for s in range(0, len(x) - n, n // 2)]
    if not frames:
        return False
    power = np.mean([np.abs(np.fft.rfft(f)) ** 2 for f in frames], axis=0)

    def at(hz):
        c = int(hz * n / RATE)
        w = max(2, int(c * 0.02))
        return power[max(0, c - w):c + w + 1].max()

    ks = np.arange(1, int(5000 / f0) + 1)
    return sum(at((k - 0.5) * f0) for k in ks) > 0.1 * sum(at(k * f0) for k in ks)


def harmonics(x, f0, relative=True):
    """Frame by frame, each harmonic's frequency and level in dB, where it
    stands over the noise: rows of (Hz, dB, k)."""
    n = 2048
    while n < 6 * RATE / f0:
        n *= 2
    hop = n // 4
    win = np.hanning(n)
    out = []
    kmax = int(min(HIGHEST_HZ, 0.45 * RATE) / f0)
    for s in range(0, len(x) - n, hop):
        spec = np.abs(np.fft.rfft(x[s:s + n] * win))
        db = 20 * np.log10(spec + 1e-9)
        # This frame's f0, from the strongest of the first few harmonics.
        est = []
        for k in range(1, min(kmax, 8) + 1):
            c = k * f0 * n / RATE
            w = max(2, int(c * 0.04))
            i = int(c) - w + int(np.argmax(spec[int(c) - w:int(c) + w + 1]))
            est.append((spec[i], (i + interp(db, i)) * RATE / n / k))
        est.sort(reverse=True)
        f = np.median([e[1] for e in est[:3]])
        if abs(1200 * math.log2(f / f0)) > 80:
            continue
        rows = []
        for k in range(1, kmax + 1):
            c = k * f * n / RATE
            w = max(1, int(f * n / RATE * 0.2))
            lo, hi = int(c) - w, int(c) + w + 1
            if hi + w >= len(spec):
                break
            i = lo + int(np.argmax(spec[lo:hi]))
            d = interp(db, i)
            level = db[i] - 0.25 * (db[i - 1] - db[i + 1]) * d
            # A peak off the harmonic is something else's: a neighbor's
            # leakage, or noise where the harmonic is too weak to show.
            if abs((i + d) * RATE / n / (k * f) - 1) > 0.03:
                continue
            # The noise: the spectrum halfway to the next harmonic.
            m = int((k + 0.5) * f * n / RATE)
            noise = np.median(db[max(0, m - w):m + w + 1])
            rows.append(((i + d) * RATE / n, level, k, noise))
        if not rows:
            continue
        top = max(r[1] for r in rows)
        total = 10 * math.log10(sum(10 ** (r[1] / 10) for r in rows))
        out += [(hz, lv, k, total) for hz, lv, k, nz in rows
                if lv > nz + NOISE_MARGIN_DB and lv > top - RANGE_DB]
    out = np.array(out).reshape(-1, 4)
    # A frame's harmonics against its own total, and only the frames of
    # the held note: a swell or the ring after the bow would otherwise put
    # one harmonic at several levels as the vibrato carries it.
    held_db = out[:, 3] > out[:, 3].max() - SWELL_DB if len(out) else []
    if relative:
        out[:, 1] -= out[:, 3]
    return out[held_db, :3]


def interp(db, i):
    """A peak's offset from bin i, from the parabola through it and its
    neighbors."""
    a, b, c = db[i - 1], db[i], db[i + 1]
    den = a - 2 * b + c
    return 0.0 if den >= 0 else max(-0.5, min(0.5, 0.5 * (a - c) / den))


def held(x, a, b):
    """The held part of a note: past its attack and short of its end."""
    a += int(0.3 * RATE)
    b -= int(0.15 * RATE)
    return x[a:b] if b - a > int(0.3 * RATE) else None


# ------------------------------------------------------------------ renders

def flat_tree(cache):
    """A copy of dsp/ whose bowed and plucked templates leave the body
    out."""
    root = os.path.join(cache, "flatdsp")
    if os.path.exists(root):
        shutil.rmtree(root)
    shutil.copytree(os.path.join(TOP, "dsp"), root)
    path = os.path.join(root, "templates", "bowed.dspt")
    with open(path) as f:
        text = f.read()
    head, sep, tail = text.partition("template bowed {")
    tail = tail.replace("in0 = body->out;", "in0 = string->out;")
    with open(path, "w") as f:
        f.write(head + sep + tail)
    return root


# Shared libraries as each platform names them; libthink.so.9 carries a
# version after the suffix.
SHARED = (".so", ".dylib", ".dll")


@functools.lru_cache(maxsize=None)
def made_from(build, tree):
    """A digest of everything a render reads, by content: genwav, the
    library and plugins it loads, and every file of the dsp tree it plays
    from. A cached file named by it is never one made from other inputs."""
    h = hashlib.sha256()
    for root, keep in ((os.path.join(build, "scripts", "genwav"), None),
                       (os.path.join(build, "libthink"), SHARED),
                       (os.path.join(build, "plugins"), SHARED), (tree, ("",))):
        files = [root] if keep is None else sorted(
            os.path.join(d, n) for d, _, names in os.walk(root) for n in names
            if any(k in n for k in keep))
        for f in files:
            h.update(os.path.relpath(f, os.path.dirname(root)).encode())
            with open(f, "rb") as fh:
                h.update(hashlib.sha256(fh.read()).digest())
    return h.hexdigest()


def digest(*parts):
    return hashlib.sha256(repr(parts).encode()).hexdigest()[:16]


def render(build, tree, dsp, midi, vel, path):
    """`dsp' playing `midi' at `vel', cached at `path' with a digest of
    all it was made from in the name."""
    text = (f'tempo 60;\nseed 1;\ninstrument v {{ dsp "{dsp}"; amp = 40; }};\n'
            f'chain v {{ stage src gen::lsystem {{ axiom = "F"; depth = 0; '
            f'notes = "{name_of(midi)}"; step = 8 beats; hold = 3 beats; vel = {vel}; }};\n'
            f'    sink {{ instrument = v; }}; }};\n')
    args = ["-q", "-m", "-s", "3.2"]
    path = f"{path[:-4]}-{digest(made_from(build, tree), text, args)}.wav"
    if os.path.exists(path):
        return read_wav(path)
    gen = path[:-4] + ".gen"
    with open(gen, "w") as f:
        f.write(text)
    env = dict(os.environ, THINK_DSP_PATH=tree)
    # genwav writes the file before it fails on a clipped or non-finite
    # render, so it is only cached once genwav has passed it.
    part = path[:-4] + ".part.wav"
    subprocess.run([os.path.join(build, "scripts", "genwav"), *args, "-p",
                    os.path.join(build, "plugins"), "-o", part, gen],
                   check=True, env=env)
    os.replace(part, path)
    os.remove(gen)
    return read_wav(path)


def string_levels(x, f0, relative=True):
    """Each harmonic's mean power over a held note, dB, by k."""
    rows = harmonics(x[int(0.6 * RATE):int(2.9 * RATE)], f0, relative)
    out = {}
    for k in np.unique(rows[:, 2]).astype(int):
        out[k] = 10 * np.log10(np.mean(10 ** (rows[rows[:, 2] == k, 1] / 10)))
    return out


# ---------------------------------------------------------------- the body

def body_tables():
    """The tables in body.cpp, and each member's radiation corner, Hz."""
    with open(os.path.join(TOP, "plugins", "filt", "body.cpp")) as f:
        src = f.read()
    tables = {}
    for _, (_, _, cxx, _, _) in MEMBERS.items():
        body = re.search(r"static const Mode " + cxx + r"\[\] = \{(.*?)\n\};", src, re.S).group(1)
        rows = re.findall(r"\{\s*([\d.]+),\s*([\d.]+),\s*([\d.]+)\s*\}", body)
        corner = re.search(r"\{ " + cxx + r", \(int\)\(sizeof " + cxx + r".*?, ([\d.]+) \}", src).group(1)
        tables[cxx] = (np.array(rows, dtype=float), float(corner))
    return tables


def response_db(modes, corner, hz):
    """The body's gain in dB at `hz', as the plugin runs it: modes is
    (..., n, 3) of Hz, Q and gain, broadcast over leading axes."""
    z = np.exp(2j * np.pi * hz / RATE)
    f, q, g = modes[..., 0:1], modes[..., 1:2], modes[..., 2:3]
    r = np.exp(-np.pi * f / (q * RATE))
    p = r * np.exp(2j * np.pi * f / RATE)
    gk = 2 * (1 - r) * g
    # u + iv rotates by p and takes x; out is g v' after the step.
    h = gk * (z / (z - p) - z / (z - np.conj(p))) / 2j
    h = h.sum(axis=-2)
    return 20 * np.log10(np.abs(h) + 1e-12) + 2 * highpass_db(corner, hz)


def highpass_db(corner, hz):
    w = 2 * np.pi * corner / RATE
    alpha = np.sin(w) / math.sqrt(2)
    cw = np.cos(w)
    z = np.exp(-2j * np.pi * hz / RATE)
    num = (1 + cw) / 2 * (1 - 2 * z + z * z)
    den = (1 + alpha) - 2 * cw * z + (1 - alpha) * z * z
    return 20 * np.log10(np.abs(num / den))


# ----------------------------------------------------------------- the data

class Imprint:
    """Recording over bare string, binned: per note, per frequency bin, the
    mean dB and a weight."""

    def __init__(self, hz, db, note, weight, labels):
        self.hz, self.db, self.note, self.weight, self.labels = hz, db, note, weight, labels
        self.notes = int(note.max()) + 1
        counts = np.bincount(note, minlength=self.notes)
        self.start = np.concatenate([[0], np.cumsum(counts)])

    def floor(self, per_octave=24):
        """The best response that is any curve at all, a level every
        1 / per_octave of an octave: its distance, what no table gets
        under, the notes' differences from each other; and its slope."""
        bins = np.round(np.log2(self.hz) * per_octave).astype(int)
        _, where = np.unique(bins, return_inverse=True)
        level = np.zeros(self.notes)
        for _ in range(30):
            r = self.db - level[self.note]
            curve = np.bincount(where, r * self.weight) / np.bincount(where, self.weight)
            r = self.db - curve[where]
            level = np.bincount(self.note, r * self.weight) / np.bincount(self.note, self.weight)
        return self.distance(curve[where])[0], self.slope(curve[where])[0]

    def distance(self, model_db, tilt=False):
        """Weighted RMS dB of what is left once each note's level is taken
        out, and with `tilt' its slope over octaves too, for each row of
        model_db (rows of len(self.hz))."""
        model_db = np.atleast_2d(model_db)
        r = self.db - model_db
        w = self.weight
        at = self.start[:-1]

        def per_note(v):
            return np.add.reduceat(v, at, axis=-1)

        sw = per_note(w)
        level = per_note(r * w) / sw
        if not tilt:
            r = r - level[:, self.note]
        else:
            x = np.log2(self.hz)
            mx = per_note(x * w) / sw
            dx = x - mx[self.note]
            # A note of a harmonic or two has no slope to speak of.
            sxx = per_note(dx * dx * w) + 1e-3 * sw
            slope = per_note(r * dx * w) / sxx
            r = r - level[:, self.note] - slope[:, self.note] * dx
        return np.sqrt((r * r * w).sum(axis=1) / w.sum())

    def slope(self, model_db):
        """The slope of model_db over octaves, dB per octave, for each
        row: of its mean power in each octave band, so a few sharp peaks
        weigh as much as the power they pass."""
        x = np.log2(self.hz)
        band = np.floor(x - x.min()).astype(int)
        w = self.weight
        model_db = np.atleast_2d(model_db)
        bands = band.max() + 1
        power = np.stack([np.bincount(band, w * 10 ** (row / 10), bands) for row in model_db])
        level = 10 * np.log10(power / np.bincount(band, w, bands))
        at = np.arange(bands) - (bands - 1) / 2
        return (level * at).sum(axis=1) / (at * at).sum()


def imprint(member, build, cache, tree):
    """The member's imprint, from the cache once it has been measured."""
    path = os.path.join(cache, f"imprint-v{IMPRINT_VERSION}-{member}-"
                               f"{digest(made_from(build, tree))}.npz")
    if os.path.exists(path):
        z = np.load(path)
        labels = [(w, d, int(m)) for w, d, m in z["labels"]]
        return Imprint(z["hz"], z["db"], z["note"], z["weight"], labels)
    data = measure(member, build, cache, tree)
    np.savez(path, hz=data.hz, db=data.db, note=data.note, weight=data.weight,
             labels=np.array(data.labels, dtype=str))
    return data


def measure(member, build, cache, tree):
    labels, hz, db, note = [], [], [], []
    for wav, dyn, lo, hi in recordings(member, cache):
        for part, midi in notes_of(read_wav(wav), lo, hi, PLAYABLE[member]):
            rec = harmonics(part, hz_of(midi))
            if len(rec) == 0:
                continue
            flat = string_levels(render(build, tree, MEMBERS[member][1], midi, VELOCITY[dyn],
                                        os.path.join(cache, "renders", f"flat-{member}-{midi}-{dyn}.wav")),
                                 hz_of(midi))
            keep = np.array([int(k) in flat for k in rec[:, 2]])
            rec = rec[keep]
            if len(rec) < 3:
                continue
            ratio = rec[:, 1] - np.array([flat[int(k)] for k in rec[:, 2]])
            # Per note, the mean of each bin, so a long note does not count
            # more than a short one.
            bins = np.round(np.log2(rec[:, 0]) * BINS_PER_OCTAVE).astype(int)
            for bn in np.unique(bins):
                sel = bins == bn
                hz.append(2 ** (bn / BINS_PER_OCTAVE))
                db.append(ratio[sel].mean())
                note.append(len(labels))
            labels.append((os.path.basename(wav), dyn, midi))
    hz, db, note = np.array(hz), np.array(db), np.array(note)
    # Each third of an octave weighs alike, over the whole set.
    third = np.floor(np.log2(hz) * 3).astype(int)
    counts = {t: c for t, c in zip(*np.unique(third, return_counts=True))}
    weight = np.array([1.0 / counts[t] for t in third])
    return Imprint(hz, db, note, weight, labels)


# ------------------------------------------------------------------ the fit

def to_genes(table):
    up = table[SIGNATURE:]
    return np.concatenate([np.zeros(SIGNATURE), np.log2(up[:, 0]), np.log2(up[:, 1]),
                           20 * np.log10(up[:, 2])])


def from_genes(x, table):
    """Rows of genes as tables. First each mode above the signature, its
    frequency and Q in octaves and its gain in dB, kept over B1+ and under
    the highest harmonic the fit hears. Then the signature modes where the
    literature puts them, each within SIGNATURE_DB of its gain in the table
    against the modes above it: a body whose low end the fit could move
    freely against its top would trade the bow's brightness, which is no
    body's, for its own."""
    x = np.atleast_2d(x)
    n, s = len(table), SIGNATURE
    up = n - s
    modes = np.empty((len(x), n, 3))
    y = x[:, s:]
    modes[:, s:, 0] = 2 ** np.clip(y[:, :up], math.log2(table[s - 1, 0] * 1.05),
                                   math.log2(HIGHEST_HZ))
    modes[:, s:, 1] = 2 ** np.clip(y[:, up:2 * up], math.log2(QMIN), math.log2(QMAX))
    modes[:, s:, 2] = 10 ** (np.clip(y[:, 2 * up:], -40, 20) / 20)
    # In frequency order, as the table is written: a maker varies each row
    # by its place, so the makers scored are the makers shipped.
    order = np.argsort(modes[:, s:, 0], axis=1)
    modes[:, s:] = np.take_along_axis(modes[:, s:], order[..., None], axis=1)
    above = np.sqrt((modes[:, s:, 2] ** 2).mean(axis=1, keepdims=True) /
                    (table[s:, 2] ** 2).mean())
    modes[:, :s, :2] = table[:s, :2]
    own = np.clip(x[:, :s], -SIGNATURE_DB, SIGNATURE_DB)
    modes[:, :s, 2] = table[:s, 2] * above * 10 ** (own / 20)
    return modes


def mode_gains(modes, hz):
    """Each mode's own gain at each of `hz': (..., n, len(hz))."""
    z = np.exp(2j * np.pi * hz / RATE)[..., None, :]
    f, q, g = modes[..., 0:1], modes[..., 1:2], modes[..., 2:3]
    r = np.exp(-np.pi * f / (q * RATE))
    p = r * np.exp(2j * np.pi * f / RATE)
    return np.abs(2 * (1 - r) * g * (z / (z - p) - z / (z - np.conj(p))) / 2j)


def dominance(modes, corner):
    """Each signature mode's gain at its own frequency over the sum of the
    others' there, each as it rings on at its own frequency through the
    radiation: how plainly it rings when the string plays it."""
    at = mode_gains(modes, modes[..., :SIGNATURE, 0]) * \
        10 ** (2 * highpass_db(corner, modes[..., :, 0:1]) / 20)
    own = np.diagonal(at[..., :SIGNATURE, :], axis1=-2, axis2=-1)
    return own / (at.sum(axis=-2) - own)


def crest(modes, corner, data):
    """The body's highest gain anywhere over its mean power gain where the
    recordings have harmonics, dB: a peaky table rings past full scale on
    what a smooth one at the same loudness does not."""
    hz = np.concatenate([np.geomspace(20, 12000, 600), modes[..., 0].reshape(-1)])
    hz = np.unique(hz)
    peak = response_db(modes, corner, hz).max(axis=-1)
    at, where = np.unique(data.hz, return_inverse=True)
    w = np.bincount(where, data.weight)
    mean = 10 * np.log10((10 ** (response_db(modes, corner, at) / 10) * w).sum(axis=-1) / w.sum())
    return peak - mean


def force(modes, corner, middleHz):
    """How much louder the body passes the middle note's harmonics from
    the third to the twelfth than its first two, dB: where a heavier bow
    is heard, as the string's upper harmonics."""
    lo = np.geomspace(0.8 * middleHz, 2.5 * middleHz, 60)
    hi = np.geomspace(2.5 * middleHz, 12.5 * middleHz, 120)

    def level(hz):
        return 10 * np.log10((10 ** (response_db(modes, corner, hz) / 10)).mean(axis=-1))

    return level(hi) - level(lo)


def maker_draw(maker, k, which):
    """body.cpp's makerDraw: a draw in [-1, 1)."""
    h = (maker * 2654435761 + (k * 2 + which) * 40503) & 0xffffffff
    h ^= h >> 15
    h = (h * 2246822519) & 0xffffffff
    h ^= h >> 13
    h = (h * 3266489917) & 0xffffffff
    h ^= h >> 16
    return (h >> 8) / (1 << 23) - 1


def made(modes, maker, size=1.0):
    """The tables as body.cpp makes them for `maker' at `size'."""
    out = modes.copy()
    n = modes.shape[-2]
    if maker:
        hz = np.array([1 + (MAKER_LOW if k < SIGNATURE else MAKER_HIGH) * maker_draw(maker, k, 0)
                       for k in range(n)])
        db = np.array([MAKER_DB * maker_draw(maker, k, 1) if k >= SIGNATURE else 0
                       for k in range(n)])
        out[..., 0] *= hz
        g = out[..., SIGNATURE:, 2]
        moved = g * 10 ** (db[SIGNATURE:] / 20)
        out[..., SIGNATURE:, 2] = moved * np.sqrt((g ** 2).sum(-1, keepdims=True) /
                                                  (moved ** 2).sum(-1, keepdims=True))
    out[..., 0] /= size
    return out


def hann_db(modes, hz, n=RATE // 2):
    """The level at `hz' of the modes' answer to a click over its first
    `n' samples under a Hann window, dB, as statecheck reads a maker's
    body: a mode that rings long counts for more than one as loud that
    dies at once, and nothing reads under -180 dB. Each mode rings as
    g Im(p^k), so each sum is geometric. The radiation is left out: it is
    flat from 1 kHz up."""
    f, q, g = modes[..., 0:1], modes[..., 1:2], modes[..., 2:3]
    r = np.exp(-np.pi * f / (q * RATE))
    p = r * np.exp(2j * np.pi * f / RATE)
    gk = 2 * (1 - r) * g
    turn = np.exp(-2j * np.pi * hz / RATE)
    total = 0
    for pole, sign in ((p, 1), (np.conj(p), -1)):
        for coef, step in ((0.5, 0), (-0.25, 1), (-0.25, -1)):
            x = pole * turn * np.exp(2j * np.pi * step / n)
            total = total + sign * coef * (1 - x ** n) / (1 - x)
    level = 4 * np.abs((gk * total / 2j).sum(axis=-2)) / n
    return np.maximum(20 * np.log10(level + 1e-30), -180)


def spread(modes, hill):
    """How far apart the table's instrument and makers 1 to 4 are, dB: the
    nearest two's mean difference from 1 to 6 kHz on a violin, where its
    bridge hill is elsewhere, as statecheck reads them."""
    hz = 1000 * hill * 6.0 ** (np.arange(40) / 39)
    db = [hann_db(made(modes, m), hz) for m in range(5)]
    return np.min([np.abs(db[i] - db[j]).mean(axis=-1)
                   for i in range(5) for j in range(i + 1, 5)], axis=0)


def section(modes, corner, levels, middleHz):
    """How much louder a section of four makers is at the middle note than
    the table's one, dB, as bowed.dspt's section sums them: four that do
    not move together at half each, so the mean of their power."""
    k = np.array(sorted(levels))
    lv = 10 ** (np.array([levels[j] for j in k]) / 10)

    def power(m):
        return (lv * 10 ** (response_db(m, corner, k * middleHz) / 10)).sum(axis=-1)

    return 10 * np.log10(np.mean([power(made(modes, m, sz)) for m, sz in SECTION], axis=0) /
                         power(modes))


def radiated(x, corner):
    """`x' through the radiation's two high-passes, which come after the
    modes in the plugin and commute with them."""
    w = 2 * np.pi * corner / RATE
    alpha, cw = np.sin(w) / math.sqrt(2), np.cos(w)
    b = np.array([(1 + cw) / 2, -(1 + cw), (1 + cw) / 2]) / (1 + alpha)
    a = np.array([-2 * cw, 1 - alpha]) / (1 + alpha)
    for _ in range(2):
        out = np.empty_like(x)
        s1 = s2 = 0.0
        for i, v in enumerate(x):
            o = b[0] * v + s1
            s1 = b[1] * v - a[0] * o + s2
            s2 = b[2] * v - a[1] * o
            out[i] = o
        x = out
    return x


def pluck_peak_ms(modes, x):
    """When the modes' answer to `x', a bare pluck already radiated, is
    loudest, ms: the 1 ms window of most energy, as mpecheck reads it."""
    modes = modes if modes.ndim == 3 else modes[None]
    f, q, g = modes[..., 0], modes[..., 1], modes[..., 2]
    r = np.exp(-np.pi * f / (q * RATE))
    p = r * np.exp(2j * np.pi * f / RATE)
    gk = 2 * (1 - r) * g
    z = np.zeros(f.shape, dtype=complex)
    y = np.empty((len(modes), len(x)))
    for i, v in enumerate(x):
        z = p * z + v
        y[:, i] = (gk * z.imag).sum(axis=-1)
    ms = RATE // 1000
    e = np.cumsum(np.pad(y * y, ((0, 0), (1, 0))), axis=1)
    return (np.argmax(e[:, ms:] - e[:, :-ms], axis=1) + ms) / ms


def cost(data, modes, corner, want):
    """What the fit minimizes, for each of a stack of tables: the distance
    with each note's level and slope out; the table's own slope against
    want's, since every note's slope out leaves the body's unseen; and dB
    for each signature mode less plain than in want's table, for a crest
    more than CREST_DB higher than its, for a middle note whose upper
    harmonics it passes less than its, for makers nearer each other than
    its or SPREAD_DB, for a section louder or softer than one player by
    more than SECTION_DB, and a ms for each that a pluck peaks after
    PLUCK_MS: each a behavior the patches are held to that a table fitted
    to the recordings alone loses."""
    modes = modes if modes.ndim == 3 else modes[None]
    at, where = np.unique(data.hz, return_inverse=True)
    model = response_db(modes, corner, at)[:, where]
    off = data.slope(model) - want["slope"]
    short = np.maximum(0, 20 * np.log10(want["dominance"] / dominance(modes, corner))).sum(axis=1)
    sharp = np.maximum(0, crest(modes, corner, data) - want["crest"] - CREST_DB)
    dull = np.maximum(0, want["force"] - force(modes, corner, want["middleHz"]))
    alike = np.maximum(0, want["spread"] - spread(modes, want["hill"]))
    apart = np.maximum(0, np.abs(section(modes, corner, want["levels"], want["middleHz"]))
                       - SECTION_DB)
    late = np.maximum(0, pluck_peak_ms(modes, want["pluck"]) - PLUCK_MS)
    return (np.sqrt(data.distance(model, tilt=True) ** 2 + (TILT_WEIGHT * off) ** 2)
            + short + sharp + dull + alike + apart + late)


def cmaes(f, x0, sigma, generations, seed):
    """Separable CMA-ES (Ros and Hansen, 2008), minimizing f over rows."""
    rng = np.random.default_rng(seed)
    dim = len(x0)
    lam = 4 + int(3 * math.log(dim)) * 2
    mu = lam // 2
    w = math.log(mu + 0.5) - np.log(np.arange(1, mu + 1))
    w /= w.sum()
    mueff = 1 / (w * w).sum()
    cs = (mueff + 2) / (dim + mueff + 5)
    ds = 1 + 2 * max(0, math.sqrt((mueff - 1) / (dim + 1)) - 1) + cs
    cc = 4 / (dim + 4)
    c1 = 2 / ((dim + 1.3) ** 2 + mueff) * (dim + 2) / 3
    cmu = min(1 - c1, 2 * (mueff - 2 + 1 / mueff) / ((dim + 2) ** 2 + mueff) * (dim + 2) / 3)
    chi = math.sqrt(dim) * (1 - 1 / (4 * dim) + 1 / (21 * dim * dim))
    m = np.array(x0, dtype=float)
    d = np.array(sigma, dtype=float)
    s = 1.0
    ps, pc = np.zeros(dim), np.zeros(dim)
    best, bestx = f(m[None, :])[0], m.copy()
    for g in range(generations):
        z = rng.standard_normal((lam, dim))
        y = z * d
        xs = m + s * y
        fx = f(xs)
        order = np.argsort(fx)
        if fx[order[0]] < best:
            best, bestx = fx[order[0]], xs[order[0]].copy()
        zw = (w[:, None] * z[order[:mu]]).sum(axis=0)
        yw = (w[:, None] * y[order[:mu]]).sum(axis=0)
        m = m + s * yw
        ps = (1 - cs) * ps + math.sqrt(cs * (2 - cs) * mueff) * zw
        hs = np.linalg.norm(ps) / math.sqrt(1 - (1 - cs) ** (2 * (g + 1))) < (1.4 + 2 / (dim + 1)) * chi
        pc = (1 - cc) * pc + hs * math.sqrt(cc * (2 - cc) * mueff) * yw
        c = d * d
        c = (1 - c1 - cmu) * c + c1 * pc * pc + cmu * (w[:, None] * y[order[:mu]] ** 2).sum(axis=0)
        d = np.sqrt(c)
        s *= math.exp(cs / ds * (np.linalg.norm(ps) / chi - 1))
    return bestx, best


def fit(data, table, corner, middleHz, hill, levels, pluck, generations, restarts):
    up = len(table) - SIGNATURE
    want = {"slope": data.slope(response_db(table, corner, data.hz))[0],
            "dominance": dominance(table, corner), "crest": crest(table, corner, data),
            "force": force(table, corner, middleHz), "middleHz": middleHz,
            "spread": min(SPREAD_DB, spread(table, hill)), "hill": hill,
            "levels": levels, "pluck": pluck}
    x0 = to_genes(table)
    sigma = np.concatenate([np.full(SIGNATURE, 3.0), np.full(up, 0.3), np.full(up, 0.5),
                            np.full(up, 6.0)])
    best, bestx = math.inf, x0
    for seed in range(restarts):
        x, v = cmaes(lambda xs: cost(data, from_genes(xs, table), corner, want),
                     x0 if seed == 0 else bestx, sigma, generations, seed)
        if v < best:
            best, bestx = v, x
    fitted = from_genes(bestx, table)[0]
    # A mode the fit leaves doing nothing would cost a mode's time for no
    # sound: the one whose going costs least goes while that is under
    # UNHEARD_DB.
    while len(fitted) > SIGNATURE:
        now = cost(data, fitted, corner, want)[0]
        without = [cost(data, np.delete(fitted, k, axis=0), corner, want)[0]
                   for k in range(SIGNATURE, len(fitted))]
        k = int(np.argmin(without))
        if without[k] - now >= UNHEARD_DB:
            break
        fitted = np.delete(fitted, SIGNATURE + k, axis=0)
    return fitted


def string_power(member, build, cache, tree, modes, corner):
    """The power a body passes of the bare string's mf notes, summed: the
    level a patch plays at."""
    total = 0.0
    lowest = {"violin": 55, "viola": 48, "cello": 36, "bass": 28}[member]
    for midi in range(lowest, lowest + 36, 3):
        x = render(build, tree, MEMBERS[member][1], midi, VELOCITY["mf"],
                   os.path.join(cache, "renders", f"flat-{member}-{midi}-mf.wav"))
        f0 = hz_of(midi)
        for k, lv in string_levels(x, f0, relative=False).items():
            total += 10 ** ((lv + response_db(modes, corner, np.array([k * f0]))[0]) / 10)
    return total


def rounded(modes):
    """The table as body.cpp will hold it: the signature modes as they
    are, those above to the nearest 5 Hz under 1 kHz, 10 under 2 kHz and
    50 over, and Q and gain to two figures."""
    out = modes.copy()
    for row in out[SIGNATURE:]:
        step = 5 if row[0] < 1000 else 10 if row[0] < 2000 else 50
        row[0] = step * round(row[0] / step)
        row[1] = float(f"{row[1]:.2g}")
    out[:, 2] = [float(f"{g:.2g}") for g in out[:, 2]]
    return out


def cxx(name, modes):
    cells = [f"{{ {hz:g}, {q:g}, {g:g} }}," for hz, q, g in modes]
    width = max(len(c) for c in cells) + 1
    lines = ["    " + " ".join(c.ljust(width) for c in cells[i:i + 4]).rstrip()
             for i in range(0, len(cells), 4)]
    return f"static const Mode {name}[] = {{\n" + "\n".join(lines) + "\n};"


def rendered_distance(data, member, build, cache):
    """The shipping patch, rendered with the build's filt::body, against
    the recordings: harmonics of the patch in place of string plus body."""
    hz, db = [], []
    for i, (wav, dyn, midi) in enumerate(data.labels):
        x = render(build, os.path.join(TOP, "dsp"), MEMBERS[member][1], midi, VELOCITY[dyn],
                   os.path.join(cache, "renders", f"shipping-{member}-{midi}-{dyn}.wav"))
        y = render(build, os.path.join(cache, "flatdsp"), MEMBERS[member][1], midi, VELOCITY[dyn],
                   os.path.join(cache, "renders", f"flat-{member}-{midi}-{dyn}.wav"))
        full = string_levels(x, hz_of(midi))
        bare = string_levels(y, hz_of(midi))
        sel = data.note == i
        k = np.round(data.hz[sel] / hz_of(midi)).astype(int)
        db.append(np.array([full.get(j, np.nan) - bare.get(j, np.nan) for j in k]))
    return np.concatenate(db)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-b", "--build", default="build", help="the build tree, for genwav and the plugins")
    ap.add_argument("--cache", default=os.path.join(TOP, "build-fit", "cache"),
                    help="where the recordings and renders are kept")
    ap.add_argument("--member", action="append", choices=list(MEMBERS),
                    help="fit only this member; repeatable")
    ap.add_argument("--generations", type=int, default=4000)
    ap.add_argument("--restarts", type=int, default=4)
    ap.add_argument("--rendered", action="store_true",
                    help="also score the shipping patches as the build renders them")
    a = ap.parse_args()

    tree = flat_tree(a.cache)
    os.makedirs(os.path.join(a.cache, "renders"), exist_ok=True)
    tables = body_tables()
    for member in a.member or list(MEMBERS):
        cxxname = MEMBERS[member][2]
        modes, corner = tables[cxxname]
        data = imprint(member, a.build, a.cache, tree)
        dyns = sorted({d for _, d, _ in data.labels}, key=list(VELOCITY).index)
        print(f"{member}: {data.notes} notes ({', '.join(f'{sum(1 for l in data.labels if l[1] == d)} {d}' for d in dyns)}), "
              f"{len(data.hz)} bins, {data.hz.min():.0f}-{data.hz.max():.0f} Hz")
        middleHz, hill = MEMBERS[member][3:5]
        midi = int(round(12 * math.log2(middleHz / 440) + 69))
        levels = string_levels(render(a.build, tree, MEMBERS[member][1], midi, VELOCITY["mf"],
                                      os.path.join(a.cache, "renders", f"flat-{member}-{midi}-mf.wav")),
                               middleHz, relative=False)
        pizz = MEMBERS[member][1].replace(".dsp", "_pizz.dsp")
        pluck = radiated(render(a.build, tree, pizz, midi, 96,
                                os.path.join(a.cache, "renders", f"pluck-{member}-{midi}.wav"))
                         [:RATE // 10], corner)
        fitted = fit(data, modes, corner, middleHz, hill, levels, pluck, a.generations, a.restarts)
        scale = math.sqrt(string_power(member, a.build, a.cache, tree, modes, corner) /
                          string_power(member, a.build, a.cache, tree, fitted, corner))
        fitted[:, 2] *= scale
        table = rounded(fitted)
        floor, asked = data.floor()
        rows = [np.zeros_like(data.hz)] + [response_db(m, corner, data.hz) for m in (modes, table)]
        for words, tilt in (("level", False), ("level and slope", True)):
            d = [data.distance(r, tilt)[0] for r in rows]
            print(f"  distance, dB, each note's {words} out: bare string {d[0]:.2f}, "
                  f"current table {d[1]:.2f}, fitted {d[2]:.2f}"
                  + (f"; any curve at all {floor:.2f}" if not tilt else ""))
        print(f"  slope, dB/octave: current table {data.slope(rows[1])[0]:.2f}, "
              f"fitted {data.slope(rows[2])[0]:.2f}, the recordings' {asked:.2f}; "
              f"signature modes' plainness {np.round(dominance(modes, corner), 2)} "
              f"-> {np.round(dominance(table, corner), 2)}, crest {crest(modes, corner, data):.1f} "
              f"-> {crest(table, corner, data):.1f} dB, force "
              f"{force(modes, corner, MEMBERS[member][3]):.1f} -> "
              f"{force(table, corner, MEMBERS[member][3]):.1f} dB")
        print(f"  makers apart {spread(modes, hill):.2f} -> {spread(table, hill):.2f} dB, "
              f"section {section(modes, corner, levels, middleHz):.2f} -> "
              f"{section(table, corner, levels, middleHz):.2f} dB, pluck peaks at "
              f"{pluck_peak_ms(modes, pluck)[0]:.0f} -> {pluck_peak_ms(table, pluck)[0]:.0f} ms")
        if a.rendered:
            got = rendered_distance(data, member, a.build, a.cache)
            ok = np.isfinite(got)
            _, note = np.unique(data.note[ok], return_inverse=True)
            sub = Imprint(data.hz[ok], data.db[ok] - got[ok], note, data.weight[ok], data.labels)
            print(f"  rendered through the build's filt::body: {sub.distance(np.zeros(ok.sum()))[0]:.2f}")
        print(cxx(cxxname, table))
        sys.stdout.flush()


if __name__ == "__main__":
    main()
