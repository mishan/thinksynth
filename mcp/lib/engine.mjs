// Runs the tree's own harnesses. Every musical answer comes from them, so
// the server, the command line and the program cannot disagree about what a
// piece or an instrument means; this file only finds them and moves bytes.

import { execFile } from 'node:child_process';
import { existsSync, realpathSync } from 'node:fs';
import { mkdir, readdir, rm, writeFile } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

// The checkout this server runs from: the tree a call names none of.
const HOME = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..');

export const OUT = process.env.THINK_MCP_OUT
    ? path.resolve(process.env.THINK_MCP_OUT)
    : path.join(os.tmpdir(), 'thinksynth-mcp');

const BUILD_NAME = /^build(-[A-Za-z0-9_.-]+)?$/;

function exec (bin, args, options)
{
    return new Promise((resolve) =>
    {
        execFile(bin, args, { maxBuffer: 256 << 20, ...options }, (error, stdout, stderr) =>
        {
            resolve({ code: error ? (error.code ?? 1) : 0, killed: Boolean(error?.killed),
                      stdout, stderr });
        });
    });
}

const realOr = (p) => { try { return realpathSync(p); } catch { return p; } };
const holds = (root, p) =>
{
    const rel = path.relative(root, p);

    return rel === '' || (rel !== '..' && !rel.startsWith('..' + path.sep) && !path.isAbsolute(rel));
};

// This repo's worktrees, by directory name. Read each time: they come and
// go while the server runs.
async function worktrees ()
{
    // This checkout as safe whoever owns it, as a container's often isn't
    // the user it runs as: the server already runs what it holds.
    const r = await exec('git', ['-c', `safe.directory=${HOME}`, '-C', HOME,
                                 'worktree', 'list', '--porcelain', '-z'],
                         { timeout: 20_000 });

    if (r.code !== 0)
        throw new Error(`git worktree list: ${(r.stderr || r.stdout).trim() || r.code}`);

    const out = [];

    for (const record of r.stdout.split('\0\0'))
    {
        const lines = record.split('\0').filter(Boolean);
        const at = lines.find(l => l.startsWith('worktree '));

        if (!at || lines.some(l => l.startsWith('prunable')))
            continue;

        try
        {
            out.push(realpathSync(at.slice('worktree '.length)));
        }
        catch
        {
            // Gone from disk but not yet pruned.
        }
    }

    return out;
}

// Which tree and build a call runs: what it names, or this checkout and
// THINK_BUILD. A harness reads THINK_PLUGIN_PATH before its -p and its
// compiled-in path, and THINK_DSP_PATH before the cwd's dsp/, so a named
// tree's harnesses get the first pointed at its plugins and not the second.
export async function resolveTree ({ tree, build } = {})
{
    if (tree === undefined)
    {
        if (build !== undefined)
            throw new Error('`build` names a directory in a `tree`; give the tree too');

        const dir = process.env.THINK_BUILD ? path.resolve(process.env.THINK_BUILD)
                                            : path.join(HOME, 'build');

        return { name: path.basename(HOME), root: HOME, build: dir,
                 plugins: path.join(dir, 'plugins'), scrub: false };
    }

    if (!/^[A-Za-z0-9_.-]+$/.test(tree) || tree === '.' || tree === '..')
        throw new Error(`'${tree}' is not a worktree's name`);

    const all = await worktrees();
    const named = all.filter(w => path.basename(w) === tree);

    if (named.length > 1)
        throw new Error(`two worktrees are named '${tree}': ${named.join(', ')}`);

    if (!named.length)
        throw new Error(`'${tree}' is not a worktree of this repo; the worktrees are: ` +
                        all.map(w => path.basename(w)).sort().join(', '));

    const root = named[0];
    const builds = (dir) => existsSync(path.join(root, dir, 'scripts', 'genwav'));
    let dir;

    if (build !== undefined)
    {
        if (!BUILD_NAME.test(build))
            throw new Error(`'${build}' is not a build directory's name (build or build-*)`);

        if (!builds(build))
            throw new Error(`${path.join(root, build)} has no scripts/genwav: not a build of the harnesses`);

        dir = build;
    }
    else
    {
        const env = process.env.THINK_BUILD && path.resolve(process.env.THINK_BUILD);
        const candidates = (await readdir(root)).filter(d => BUILD_NAME.test(d) && builds(d)).sort();

        if (env && holds(root, realOr(env)) && existsSync(path.join(env, 'scripts', 'genwav')))
            dir = path.relative(root, realOr(env));
        else if (builds('build'))
            dir = 'build';
        else if (candidates.length === 1)
            dir = candidates[0];
        else
            throw new Error(candidates.length
                ? `${root} has builds ${candidates.join(', ')}: name one as \`build\``
                : `${root} has no build of the harnesses (a build or build-* directory with ` +
                  `scripts/genwav): cmake -S . -B build && cmake --build build`);
    }

    const at = path.join(root, dir);

    return { name: tree, root, build: at, plugins: path.join(at, 'plugins'), scrub: true };
}

export function harness (tree, name)
{
    const bin = path.join(tree.build, 'scripts', name);

    if (existsSync(bin))
        return bin;

    if (!existsSync(path.join(tree.root, 'scripts', `${name}.cpp`)))
        throw new Error(`${tree.name} predates ${name}: its scripts/ has no ${name}.cpp ` +
                        `(the tools are this server's; the harnesses are the tree's)`);

    throw new Error(`${bin} is missing: build it (cmake --build ${tree.build}), or ` +
                    (tree.scrub ? 'name another of the tree\'s builds as `build`'
                                : 'configure one (cmake -S . -B build) or set THINK_BUILD to a build'));
}

// From the top of the tree, which is where a piece's `dsp "ts1.dsp"` and
// dspcatalog's corpus are found.
export function run (tree, name, args, { timeout = 600_000, signal } = {})
{
    const env = { ...process.env };

    if (tree.scrub)
    {
        env.THINK_PLUGIN_PATH = tree.plugins;
        delete env.THINK_DSP_PATH;
    }

    return exec(harness(tree, name), args, { cwd: tree.root, timeout, signal, env });
}

// What a dry run of the build says is left to do; null when nothing is,
// when the build is not ninja's, or when there is no ninja to ask.
export async function stale (tree, signal)
{
    if (!existsSync(path.join(tree.build, 'build.ninja')))
        return null;

    const r = await exec('ninja', ['-C', tree.build, '-n'],
                         { timeout: 60_000, signal,
                           env: { ...process.env, NINJA_STATUS: '[%f/%t] ' } });

    if (r.code === 'ENOENT' || r.code === 'ABORT_ERR')
        return null;

    if (r.code !== 0)
        return `could not ask ninja whether ${tree.build} is current: ` +
               (r.stderr || r.stdout).trim().split('\n').pop();

    if (/no work to do/.test(r.stdout))
        return null;

    if (/Re-running CMake/.test(r.stdout))
        return `stale build: CMake has to run again in ${tree.build}, and then what it ` +
               `finds; ninja -C ${tree.build}`;

    const steps = r.stdout.split('\n').map(l => /^\[\d+\/(\d+)\]\s*(.*)$/.exec(l)).filter(Boolean);
    const first = steps.slice(0, 3).map(m => m[2]).join('; ');

    const n = steps.length ? +steps[0][1] : 0;

    return `stale build: ${n || 'some'} step${n === 1 ? '' : 's'} out of date in ` +
           `${tree.build} (${first}); ninja -C ${tree.build}`;
}

export function json (result, what)
{
    try
    {
        return JSON.parse(result.stdout);
    }
    catch
    {
        throw new Error(`${what} gave no JSON (exit ${result.code}): ` +
                        (result.stderr || result.stdout).slice(0, 2000));
    }
}

let made = 0;
const kept = [], evicted = [], busy = new Map();
const KEEP = Math.max(1, Number(process.env.THINK_MCP_KEEP) || 32);

// Told the directory a call made is being taken away, so what pointed into
// it can be forgotten too.
export function onEvict (fn)
{
    evicted.push(fn);
}

// One tool call's directories: each made for it is in use until it ends,
// and gone then unless kept -- only what a person may come back for, a
// render or an audition, counts against KEEP.
export class Call
{
    constructor (signal, tree)
    {
        this.signal = signal;
        this.tree = tree;
        this.made = [];
        this.used = [];
        this.warnings = [];
        this.checked = false;
    }

    async workdir (kind)
    {
        const dir = path.join(OUT, `${kind}-${Date.now()}-${process.pid}-${made++}`);

        await mkdir(dir, { recursive: true });
        this.made.push(dir);
        this.use(dir);

        return dir;
    }

    keep (dir)
    {
        kept.push(dir);
    }

    use (dir)
    {
        this.used.push(dir);
        busy.set(dir, (busy.get(dir) ?? 0) + 1);
    }

    async run (name, args, options = {})
    {
        if (!this.checked)
        {
            this.checked = true;

            const note = await stale(this.tree, this.signal);

            if (note)
                this.warnings.push(note);
        }

        return run(this.tree, name, args, { ...options, signal: this.signal });
    }

    inside (file)
    {
        return inside(this.tree, file);
    }

    source (args, dir, name)
    {
        return source(this.tree, args, dir, name);
    }

    async end ()
    {
        for (const dir of this.used)
            busy.get(dir) > 1 ? busy.set(dir, busy.get(dir) - 1) : busy.delete(dir);

        await Promise.all(this.made.filter(dir => !kept.includes(dir))
                                   .map(dir => rm(dir, { recursive: true, force: true })));
        await prune();
    }
}

// Only the last KEEP kept directories stay, less any a running call is
// still using, which go after it. Taken off the list before the first
// await, so two calls pruning at once never pick the same one.
async function prune ()
{
    const gone = [];

    for (let i = 0; i < kept.length && kept.length > KEEP; )
        if (busy.has(kept[i]))
            i++;
        else
            gone.push(...kept.splice(i, 1));

    for (const dir of gone)
        evicted.forEach(fn => fn(dir));

    await Promise.all(gone.map(dir => rm(dir, { recursive: true, force: true })));
}

// A path a call names, from the top of the tree: in the tree, or among what
// this server wrote.
export function inside (tree, file)
{
    const at = path.resolve(tree.root, file);

    if (!holds(tree.root, at) && !holds(OUT, at))
        throw new Error(`${file} is outside the tree, ${tree.root}, and ${OUT}`);

    return at;
}

// Text or a path: a piece or graph handed over as text is written where a
// harness can read it; a path is used as it is.
export async function source (tree, { text, path: file }, dir, name)
{
    if (file)
        return inside(tree, file);

    if (typeof text !== 'string')
        throw new Error('give the text, or a path to the file');

    const at = path.join(dir, name);

    await writeFile(at, text);

    return at;
}
