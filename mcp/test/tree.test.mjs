// A call names the tree it plays: another worktree of this repo, with a
// patch only it has and builds of its own, and nothing else -- not a
// directory that is not a worktree, not a build without harnesses.

import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { copyFileSync, mkdirSync, mkdtempSync, rmSync, symlinkSync, utimesSync,
         writeFileSync } from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { after, before, test } from 'node:test';
import { fileURLToPath } from 'node:url';

import { Client } from '@modelcontextprotocol/sdk/client/index.js';
import { StdioClientTransport, getDefaultEnvironment }
    from '@modelcontextprotocol/sdk/client/stdio.js';

const here = path.dirname(fileURLToPath(import.meta.url));
const repo = path.resolve(here, '..', '..');
const build = process.env.THINK_BUILD ? path.resolve(process.env.THINK_BUILD)
                                      : path.join(repo, 'build');
const scratch = mkdtempSync(path.join(process.env.TMPDIR || os.tmpdir(), 'mcptree-'));
const name = path.basename(scratch);
const wt = path.join(scratch, name);
const decoy = path.join(scratch, 'decoy');
let client;

// The stale-build check asks ninja, which a machine need not have; its
// tests are skipped there, as the server skips the check.
const ninja = (() => { try { execFileSync('ninja', ['--version'], { stdio: 'pipe' }); return true; } catch { return false; } })();

const git = (...args) => execFileSync('git', ['-c', `safe.directory=${repo}`, '-C', repo, ...args],
                                       { stdio: 'pipe' });

before(async () =>
{
    git('worktree', 'add', '--detach', wt, 'HEAD');
    mkdirSync(path.join(wt, 'dsp'), { recursive: true });
    copyFileSync(path.join(here, 'gain.dsp'), path.join(wt, 'dsp', 'onlyhere.dsp'));
    // A plugin root holding one plugin, and a patch of the same name as
    // the tree's that does not load: read first, either would be played.
    mkdirSync(path.join(decoy, 'plugins', 'osc'), { recursive: true });
    symlinkSync(path.join(build, 'plugins', 'osc', 'simple.so'),
                path.join(decoy, 'plugins', 'osc', 'simple.so'));
    mkdirSync(path.join(decoy, 'dsp'));
    writeFileSync(path.join(decoy, 'dsp', 'onlyhere.dsp'), 'this is not a patch\n');

    // Two builds, so none is the default; two that are not builds of the
    // harnesses, one configured and never built.
    symlinkSync(build, path.join(wt, 'build-a'));
    symlinkSync(build, path.join(wt, 'build-b'));
    mkdirSync(path.join(wt, 'build-web'));
    mkdirSync(path.join(wt, 'build-configured', 'scripts'), { recursive: true });

    // A build whose ninja file has one step and holds one harness.
    const fake = path.join(wt, 'build-fake');

    mkdirSync(path.join(fake, 'scripts'), { recursive: true });
    symlinkSync(path.join(build, 'scripts', 'genwav'), path.join(fake, 'scripts', 'genwav'));
    symlinkSync(path.join(build, 'plugins'), path.join(fake, 'plugins'));
    writeFileSync(path.join(fake, 'build.ninja'),
                  'rule copy\n  command = cp $in $out\nbuild out: copy in\n');
    writeFileSync(path.join(fake, 'in'), '');
    writeFileSync(path.join(fake, 'out'), '');

    client = new Client({ name: 'test', version: '0' });
    await client.connect(new StdioClientTransport({
        command: process.execPath, args: [path.join(here, '..', 'server.mjs')],
        env: { ...getDefaultEnvironment(), THINK_BUILD: build, TMPDIR: scratch,
               THINK_PLUGIN_PATH: path.join(decoy, 'plugins'),
               THINK_DSP_PATH: path.join(decoy, 'dsp') } }));
});

// Each step whatever the one before did, so a failed add leaves nothing.
after(async () =>
{
    await client?.close().catch(() => {});

    try
    {
        git('worktree', 'remove', '--force', wt);
    }
    catch
    {
        // Never added.
    }

    rmSync(scratch, { recursive: true, force: true });
});

async function answer (tool, args)
{
    const r = await client.callTool({ name: tool, arguments: args });

    return { error: r.isError ? r.content[0].text : null,
             value: r.isError ? null : JSON.parse(r.content[0].text),
             warning: r.content[1]?.text ?? null };
}

test('a patch only a worktree has plays there, on its build', async () =>
{
    const there = await answer('dsp_check', { path: 'dsp/onlyhere.dsp', tree: name, build: 'build-a' });

    assert.equal(there.error, null);
    assert.ok(there.value.ok, there.value.load);
    assert.deepEqual(there.value.controls.map(c => c.name), ['gain']);

    const home = await answer('dsp_check', { path: 'dsp/onlyhere.dsp' });

    assert.ok(home.error || !home.value.ok, 'the server\'s own checkout has no such patch');
});

test('a named tree plays its own plugins and patches whatever the environment says', async () =>
{
    const nodes = await answer('catalog_nodes', { tree: name, build: 'build-a' });

    assert.equal(nodes.error, null);
    assert.ok(nodes.value.some(n => n.node === 'math::mul'), 'more than the decoy\'s one plugin');

    const piece = 'name "t";\ntempo 60;\ninstrument a { dsp "onlyhere.dsp"; };\n' +
                  'chain c { stage s gen::euclid { steps = 1; fills = 1; notes = "C4"; ' +
                  'period = 1 beats; hold = 0.5 beats; vel = 90; }; sink { instrument = a; }; };\n';
    const checked = await answer('piece_check', { text: piece, tree: name, build: 'build-a' });

    assert.equal(checked.error, null);
    assert.ok(checked.value.ok, JSON.stringify(checked.value.errors));
});

test('only a worktree of this repo is a tree', async () =>
{
    for (const [tree, why] of [['no-such-tree', /not a worktree of this repo; the worktrees are: .*\b/],
                               ['mcp', /not a worktree of this repo/],
                               [name.slice(0, -1), /not a worktree of this repo/],
                               ['../' + name, /not a worktree's name/],
                               ['..', /not a worktree's name/]])
    {
        const r = await answer('catalog_stages', { tree, build: 'build-a' });

        assert.match(r.error ?? '', why, tree);
    }

    const r = await answer('catalog_stages', { tree: 'no-such-tree' });

    assert.ok(r.error.includes(name), 'the refusal lists the worktrees');
});

test('a tree\'s build is one that holds harnesses, named when there are several', async () =>
{
    const several = await answer('catalog_stages', { tree: name });

    assert.match(several.error ?? '', /has builds build-a, build-b, build-fake: name one/);

    for (const [b, why] of [['build-web', /has no scripts\/genwav/], ['scripts', /not a build directory's name/],
                            ['build-a/../build-b', /not a build directory's name/]])
        assert.match((await answer('catalog_stages', { tree: name, build: b })).error ?? '', why, b);

    assert.match((await answer('catalog_stages', { build: 'build-a' })).error ?? '', /give the tree too/);
});

test('a path out of the tree is refused under any tree', async () =>
{
    // The second is a sibling whose name starts with the tree's.
    for (const file of ['../../outside.gen', `../${name}x/a.gen`])
    {
        const r = await answer('piece_check', { path: file, tree: name, build: 'build-a' });

        assert.match(r.error ?? '', /outside the tree/, file);
    }
});

test('a stale build warns, beside an answer of the usual shape', { skip: !ninja && 'no ninja' }, async () =>
{
    const fake = path.join(wt, 'build-fake');
    const ask = () => answer('catalog_stages', { tree: name, build: 'build-fake', name: 'euclid' });

    execFileSync('ninja', ['-C', fake], { stdio: 'pipe' });

    const fresh = await ask();

    assert.equal(fresh.value[0].name, 'euclid');
    assert.equal(fresh.warning, null);

    const later = Date.now() / 1000 + 60;

    utimesSync(path.join(fake, 'in'), later, later);

    const stale = await ask();

    assert.equal(stale.value[0].name, 'euclid');
    assert.match(stale.warning ?? '', /stale build: 1 step out of date in .*build-fake \(cp in out\)/);
});

// After the test above, so build-fake is stale: a call that fails keeps
// the warning, which is often why it failed.
test('a harness the tree has no source for says the tree predates it', async () =>
{
    rmSync(path.join(wt, 'scripts', 'dspnodes.cpp'));

    const r = await answer('catalog_nodes', { tree: name, build: 'build-fake' });

    assert.match(r.error ?? '', new RegExp(`${name} predates dspnodes`));
    if (ninja)
        assert.match(r.error, /warning: stale build/);
});
