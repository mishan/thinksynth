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

#ifndef NODE_EDIT_H
#define NODE_EDIT_H 1

/*
 * Changing one value in a .dsp, by editing the text.
 *
 * The alternative -- re-emitting the parsed model -- would lose the 391
 * comments across the corpus, fold `5 ms' to `220.5', and write out dozens of
 * args buildArgMap() synthesised that nobody authored. So this finds the one
 * assignment being changed and rewrites only its right-hand side. Every other
 * byte of the file is copied through.
 *
 * What the grammar allows is narrower than it looks, and the writer is held to
 * it:
 *
 *   - Numbers are `[0-9]+(\.[0-9]*)?'. No exponent, so a value that needs one
 *     cannot be written at all.
 *   - Negatives exist only as a unary-minus rule over that, so `-0.5' is fine
 *     but `-5 ms' would parse as -(5 ms) -- which is what we want anyway.
 *   - `5 ms' means 5 * <the synth's sample rate> / 1000 and `50%' means
 *     50 * TH_MAX / 100. Both are exactly invertible, so a value written with
 *     a unit comes back with the same unit rather than as a folded raw
 *     number. The rate matters: the loader folds at the rate the synth is
 *     running at, so a writer that unfolded at any other one would rewrite
 *     `500 ms' as `459 ms' on the first save of a `-r 48000' session. Both
 *     sides go through thUnits.h.
 *
 * Anything it cannot express, it refuses and says why, rather than writing
 * something that parses to a different number.
 *
 * TEXT IN, TEXT OUT. Every edit is a function of the file's text: it takes
 * the source, changes the bytes it means to change, and hands it back.
 * Where the text came from is the caller's business. On the desktop it is
 * a file, and the filename overload of each is the three lines that read
 * it, call the text one, and write it back -- writing nothing at all when
 * the edit changed no byte. In a browser tab there is no file: the
 * document is the patch, the text comes out of a CRDT and the new text
 * goes back in as a splice. Both get the same edits, which is the point --
 * an edit made in a room has to be the edit the desktop would have made,
 * byte for byte, or the two stop agreeing about what a patch is.
 */

#include <string>
#include <utility>
#include <vector>

using std::pair;
using std::string;
using std::vector;

class NodeEdit {
public:
    enum Result {
        OK = 0,
        NO_NODE,        /* no `node <name>' block in the file      */
        NOT_A_VALUE,    /* the arg is wired to something           */
        UNWRITABLE,     /* no way to spell this number             */
        REFUSED,        /* the edit does not make sense            */
        IO_ERROR
    };

    /* Sets `<node> { <arg> = <value>; }'.
     *
     * If the block has no such assignment -- the arg exists only because
     * buildArgMap() invented it -- one is inserted before the closing brace.
     *
     * `why' gets a sentence suitable for showing to a person.
     */
    static Result setValue (const string &filename, const string &node,
                            const string &arg, double value, string &why);

    /* Points `<node>.<arg>' at `<srcNode>-><srcPort>'. Adds the line if the
       file did not have one. Connecting something to where it already is
       connected changes no byte of the file.

       Does not judge whether the connection is sensible -- that needs the
       graph, which knows the io node is really two boxes. See
       NodeGraph::canConnect. */
    static Result connect (const string &filename, const string &node,
                           const string &arg, const string &srcNode,
                           const string &srcPort, string &why);

    /* Points `<node>.<arg>' at a control: `@<control>'.
    
       Separate from connect() rather than inferred from the source name,
       because the spelling is genuinely different -- `@blim', not
       `blim->blim' -- and guessing from a name that happens to start with an
       @ would be the kind of cleverness that fails on the one .dsp that names
       a node oddly. The caller knows which it has; the graph marks it. */
    static Result connectControl (const string &filename, const string &node,
                                  const string &arg, const string &control,
                                  string &why);

    /* Replaces a connection -- a `node->port' or a `@control' -- with a plain
       value, leaving the line in place. To the engine `in = 0;' and no line at
       all are the same thing, and keeping the line preserves its trailing
       comment and makes a reconnect restore the file exactly. */
    static Result disconnect (const string &filename, const string &node,
                              const string &arg, double value, string &why);

    /* Sets a top-level `@<name> = <value>;' -- one of the .dsp's control
       declarations.

       These live outside any node block, so this looks for the line at brace
       depth zero rather than inside a `node' body. As with setValue, writing
       the value already there changes no byte. */
    static Result setChanArg (const string &filename, const string &name,
                              double value, string &why);

    /* Appends `node <name> <cat>::<plugin> { };' before the `io' line.
    
       Before the io line because the grammar wants every node defined by the
       time `io <name>;' names one, and because that is where every shipped
       .dsp puts its last node. Refuses a name the file already uses, and a
       name the lexer would not accept as a WORD. */
    static Result addNode (const string &filename, const string &node,
                           const string &plugin, string &why)
    {
        return addNode(filename, node, plugin,
                       vector<pair<string, double> >(), why);
    }

    /* With initial values -- the defaults the plugin declares for its own args.
    
       Several plugins special-case a zero in their callback: osc::simple reads
       `amp = 0' as full scale and `mul = 0' as multiply by one. Those are
       defaults that were written where nothing could read them, so a node the
       editor added came out saying `amp = 0' and left the reader to know what
       that meant. buildArgMap() loads them now, so writing them changes no
       sound either way -- they are the plugin's own zero-cases -- and makes
       the file say what it does instead of leaving the reader to know it.
    
       A value this writer cannot spell is skipped, not fatal: the node is a
       valid node without the line. */
    static Result addNode (const string &filename, const string &node,
                           const string &plugin,
                           const vector<pair<string, double> > &initial,
                           string &why);

    /* Removes a node's block, and every `= <node>->...' that referred to it.
    
       Both, because leaving the references would make the file stop parsing:
       setPointers warns and the node resolves to nothing. `removed' gets the
       count of references rewritten, which is worth telling the user -- it is
       the part of a delete they did not ask for. */
    static Result removeNode (const string &filename, const string &node,
                              int &removed, string &why);

    /* Writes a new .dsp containing nothing but what it takes to load: the
       three info strings, an io node, and the `io' line naming it.
    
       There is no such thing as a valid empty .dsp -- without an io node
       finishParse rejects the file -- so "new" has to mean this rather than a
       blank page. Refuses to overwrite. */
    static Result createFile (const string &filename, const string &name,
                              const string &author, string &why)
    {
        return createFile(filename, name, author, false, why);
    }

    /* With `replace', writes over a file that is already there.

       For a caller that has already asked -- the GUI's Save dialog does its
       own overwrite confirmation. The point of the flag is that such a caller
       no longer has to delete the file first to get past the refusal above:
       doing that destroyed the user's .dsp before finding out whether the new
       one could be written at all. writeLines renames a temporary into place,
       so the old file survives until the new one is complete. */
    static Result createFile (const string &filename, const string &name,
                              const string &author, bool replace, string &why);


    /* ---- the same edits, over the text rather than over a file ----
     *
     * Every edit below is a function of the patch's bytes, and the ones
     * above are three lines each of read, call, write. A caller that has
     * no file -- a browser tab, where the document *is* the patch and the
     * new text goes back into a CRDT as a splice -- calls these.
     *
     * A scope of their own rather than overloads: a filename and a patch
     * are both strings, and `setValue(work_, ...)' with a non-const
     * `work_' would silently have picked the text one and edited the
     * filename. Which it did, for about an hour.
     */
    struct Text {
        static Result setValue (string &source, const string &node,
                                const string &arg, double value,
                                string &why);

        /* With `saved', as setChanArg below: a value that is what `saved'
           says goes back in `saved''s spelling. */
        static Result setValue (string &source, const string &node,
                                const string &arg, double value,
                                const string &saved, string &why);

        static Result connect (string &source, const string &node,
                               const string &arg, const string &srcNode,
                               const string &srcPort, string &why);

        static Result connectControl (string &source, const string &node,
                                      const string &arg,
                                      const string &control, string &why);

        static Result disconnect (string &source, const string &node,
                                  const string &arg, double value,
                                  string &why);

        /* A parameter of the use `node' set here, at `value', where it is
           its template's knob; or, not `bound', given back to the
           template's default and knob, its line removed. */
        static Result setBound (string &source, const string &node,
                                const string &arg, bool bound, double value,
                                string &why);

        static Result setChanArg (string &source, const string &name,
                                  double value, string &why);

        /* With `saved', the file as it was last read or written: a value
           that is what `saved' says goes back in `saved''s spelling, so a
           slider moved and put back leaves `0.50' as it found it rather than
           as `0.5'. */
        static Result setChanArg (string &source, const string &name,
                                  double value, const string &saved,
                                  string &why);

        static Result addNode (string &source, const string &node,
                               const string &plugin,
                               const vector<pair<string, double> > &initial,
                               string &why);

        /* Without the plugin's own defaults, for a caller that has no
           catalogue to ask for them. */
        static Result addNode (string &source, const string &node,
                               const string &plugin, string &why)
        {
            return addNode(source, node, plugin,
                           vector<pair<string, double> >(), why);
        }

        static Result removeNode (string &source, const string &node,
                                  int &removed, string &why);

        static Result addControl (string &source, const string &name,
                                  double value, double min, double max,
                                  const string &label, const string &group,
                                  string &why);

        static Result setControlMeta (string &source, const string &name,
                                      double min, double max,
                                      const string &label,
                                      const string &group, string &why);

        static Result removeControl (string &source, const string &name,
                                     int &removed, string &why);

        /* Replaces the arithmetic `node'.`arg' is written as with `text',
           the whole statement on its last line if it ran over several,
           the comments of the lines before kept above it. Refused for an
           arg that is not arithmetic, one a line shares, and text that
           could not stand between a `=' and a `;'. Whether the result
           parses is the caller's to find out. */
        static Result setExpression (string &source, const string &node,
                                     const string &arg, const string &text,
                                     string &why);

        /* True if setExpression may replace `node'.`arg', with the text
           the file writes it as -- its lines joined by single spaces. */
        static bool expression (const string &source, const string &node,
                                const string &arg, string &text);

        /* Renames a node: its block, the `io' line if it is the io node,
           and every `<node>->port' reading it. An array is renamed by its
           plain name, every element with it; one element is refused. So is
           a name another node has or the lexer would not read back. Comments
           and strings are left as they are, and so are the editor's
           `# @layout' lines, which NodeLayout::Text::rename carries. */
        static Result renameNode (string &source, const string &node,
                                  const string &to, string &why);

        /* Renames a control: its `@name' block, every `@name' reading
           it and a `controller' block's `axis = "name"' binding it, with
           the same refusals. */
        static Result renameControl (string &source, const string &name,
                                     const string &to, string &why);

        /* A header statement -- `name', `author', `description' or
           `category' -- set to `value', or taken out for an empty one. A
           field the file has not goes where every shipped file keeps it, in
           that order. Refused for an empty name, which a patch cannot do
           without, and UNWRITABLE for a quote or a line break, which the
           lexer's strings cannot hold. */
        static Result setInfo (string &source, const string &field,
                               const string &value, string &why);

        /* A new patch's text. No `replace': nothing exists to be
           replaced. */
        static Result createFile (string &source, const string &name,
                                  const string &author, string &why);

        /* True if `node'.`arg' is written by a line other things share:
           `node' is one element of an array, or `arg' one of the lines a
           `[]' writes in the io node. The edits that would change all of
           them at once are refused there. */
        static bool shared (const string &source, const string &node,
                            const string &arg);

        static Result find (const string &source, const string &node,
                            const string &arg);
    };

    /* True if `name' is something the lexer will read back as a node name. */
    static bool validName (const string &name);

    /* Adds a control: the five-line `@name' block a .dsp uses to declare
       something worth playing with.
    
           @blim = 0.5;
           @blim.widget = 1;
           @blim.min = 0;
           @blim.max = 2;
           @blim.label = "Band Limit";
    
       Written before the first node, which is where all 206 of them sit in
       the shipped files. The label may be empty; it may not contain a quote,
       because the lexer's string is `"[^"\n]*"' with no escapes at all. */
    static Result addControl (const string &filename, const string &name,
                              double value, double min, double max,
                              const string &label, string &why)
    {
        return addControl(filename, name, value, min, max, label, "", why);
    }

    /* With a group: `@name.group = "Envelope"'. Controls sharing a group are
       drawn as one titled block against the node they drive, which is how an
       ADSR's four sliders are actually thought about. Same constraint as the
       label -- no quote, the lexer has no escape for one. */
    static Result addControl (const string &filename, const string &name,
                              double value, double min, double max,
                              const string &label, const string &group,
                              string &why);

    /* Changes a control's range, label and group -- the `@name.min', `.max',
       `.label' and `.group' lines around a declaration that already exists.

       The same splice as setChanArg, applied four times and written once, so a
       range change is one rename-into-place rather than four. Everything the
       single-value case obeys applies here too. A `.max' spelled `2000ms'
       keeps its unit, because the grammar's conversion is exactly invertible
       and handing back the folded sample count would be correct and
       unreadable. A range is compared by value rather than by spelling, so a
       `.max' of `th_max' survives a write of 1 with its six characters intact.
       And a range written with arithmetic, or with a name this cannot read, is
       UNWRITABLE rather than quietly replaced by the number it happens to
       evaluate to today -- both halves of the range, since half a range this
       editor cannot read back is worse than none of it.

       A line the file does not have is added at the end of the control's
       block. The parser only requires that `@x.min' follow `@x' -- before it
       there is nothing to modify -- so the canonical order addControl() writes
       is for a reader rather than a requirement, and reordering someone's file
       to match it would be an edit they did not ask for.

       An empty label or group *removes* that line rather than writing `""'. A
       control that never had a label and one whose label was cleared should be
       the same file.

       If the new range no longer contains the control's value, the value is
       clamped into it. Narrowing a range around a value outside it otherwise
       leaves a slider that cannot reach what the file says and that moves the
       instant it is touched. */
    static Result setControlMeta (const string &filename, const string &name,
                                  double min, double max, const string &label,
                                  const string &group, string &why);

    /* Removes a control's whole block, and rewrites every `= @name' that
       read from it. Same reasoning as removeNode: a dangling reference makes
       the file load with the arg silently reading zero. */
    static Result removeControl (const string &filename, const string &name,
                                 int &removed, string &why);

    /* True if `label' can be written as a .dsp string. */
    static bool validLabel (const string &label);

    /* OK if the file has an explicit `<node> { <arg> = ...; }'. Distinguishes
       an arg the author wrote from one buildArgMap() invented, which is the
       difference between changing a line and adding one. */
    static Result find (const string &filename, const string &node,
                        const string &arg);

    /* Formats a number the way the grammar accepts it: plain decimal, no
       exponent, no trailing zeros. Returns false if it cannot be done, which
       is what the caller must not paper over. */
    static bool format (double value, string &out);

    /* Formats `value' using the unit `units' ("ms", "%", or empty), inverting
       the grammar's conversion so the file keeps the unit it had. */
    static bool formatWithUnits (double value, const string &units,
                                 string &out);

    /* A right-hand side that is one number, a unit or a named constant
       allowed (`5 Hz', `-6 dB'), folded as the grammar folds it; false for
       anything else, arithmetic included. */
    static bool valueOf (const string &rhs, double &out);

    /* The unit suffix on a right-hand side, or "" if there is none. Public
       because the round-trip check wants to assert on it. */
    static string unitsOf (const string &rhs);

    static const char *resultText (Result r);
};

#endif /* NODE_EDIT_H */
