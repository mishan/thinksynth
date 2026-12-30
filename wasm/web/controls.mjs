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

/* The solo page's bar, as a person uses it, for the page tests. */

/* A mode, from the tabs, or from the menu a phone has in their place. */
export async function pickMode (page, mode)
{
    await page.locator('#modes, #modemenu').filter({ visible: true })
        .waitFor();

    const tabs = await page.isVisible('#modes');
    const menu = !tabs && await page.isVisible('#modefold') ? '#modefold'
        : '#mode';
    const framed = menu === '#modefold' ||
        (tabs && !await page.isVisible('#modes input[value="grow"]'));
    /* The frame has Grow among a patch's views. */
    const pick = framed && mode === 'grow' ? 'patch' : mode;

    if (tabs)
        await page.check(`#modes input[value="${pick}"]`);
    else
        await page.selectOption(menu, pick);

    if (pick !== mode)
        await page.click('.frameviews label:has([value="growview"])');
}

/* Play and Stop are one button, so each is pressed only where the button
   says it. */
async function press (page, says)
{
    if (await page.textContent('#play') === says)
        await page.click('#play');
}

export const play = (page) => press(page, 'Play');
export const stop = (page) => press(page, 'Stop');

/* The synth loaded, and its sound turned on by a press, on nothing, as
   anybody's first one does. */
export async function started (page)
{
    await page.waitForFunction(
        () => !document.getElementById('loadpiece').disabled, null,
        { polling: 100, timeout: 60000 });
    await page.mouse.click(1, 1);
}

/* The page as it is before its synth has loaded, for as long as a test
   wants: called before the page is opened, and what it returns lets the
   synth load. */
export async function holdSynth (page)
{
    let go;
    const gate = new Promise((resolve) => { go = resolve; });

    await page.route('**/thinkweb.wasm', async (r) =>
    {
        await gate;
        await r.continue();
    });

    return go;
}
