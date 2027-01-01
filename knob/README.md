<!--
  Copyright (C) 2004-2026 The thinksynth authors

  This program is free software; you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by the
  Free Software Foundation; either version 2 of the License, or (at your
  option) any later version.

  This program is distributed in the hope that it will be useful, but
  WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General
  Public License for more details.

  You should have received a copy of the GNU General
  Public License along with this program; if not, write to the
  Free Software Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
-->

# turn-knob

A knob, fader and bar for the web, with no dependencies: `<turn-knob>`, a custom element
over a real `<input type="range">`. Load `knob.css` and `knob.js`; open
`demo.html` from any static server to try it.

```html
<turn-knob label="Pitch" travel="ratio" min="20" max="20000" default="600"
           decimals="1" unit="Hz" unitlong="hertz"></turn-knob>
```

## Properties

Each is also an attribute, in lower case.

| Property | | Default |
|---|---|---|
| `label` | the name above it; to name it from outside, leave this out and put `aria-labelledby` on the element | none |
| `min`, `max` | the range | 0, 1 |
| `step` | the detents a turn or a key stops at, 0 for none; not how finely a value shows | 0 |
| `decimals` | how finely the value shows and rounds, 0 to 12 | 2 |
| `unit`, `unitLong` | shown, and spoken | none |
| `default` | what a reset goes back to | `min` |
| `value` | | `default` |
| `travel` | `even`; `ratio` (needs `min` > 0); `cubed` (needs `min` = 0) | `even` |
| `size` | `l`, `m` or `s`, of a knob | `m` |
| `shape` | `knob`; `fader`, upright; `bar`, a name and number over a strip | `knob` |
| `locked` | shows a value that cannot be changed | false |
| `widens` | `min` and `max` are only advice: a value set or typed may pass them, and the travel widens to reach it, and stays widened | false |

Removing an attribute brings back its default.

`position` (read only) is how far along its travel the value is, 0 to 1, and
`turnTo(position, fine)` sets the value a turn that far would land on, for
another control that moves this one. Like setting `value`, it fires nothing.

Colors: `--knob-cap`, `--knob-low`, `--knob-high`, `--knob-edge`,
`--knob-ink`, `--knob-val`. The defaults are light or dark by the page's
`color-scheme`.

## Events

Both bubble. `input` for each value a person makes; `change` once at the end
of an act (a drag, a key, a wheel come to rest, a typed value, a reset) if
the value differs from before it. Setting `value` fires neither, and is not
taken while a person drags, types or turns the wheel. Locking it, or removing
it, ends what the person was doing; text not yet kept is dropped.

## Rules

| | |
|---|---|
| Mouse, pen | drag up or right to raise; 250 px is the range; the first 2 px do nothing |
| Finger | drag sideways, after 6 px; more up or down than sideways scrolls. Sliding away slows it: full speed to 40 px, a tenth from 160 px |
| A fader | up and down, by the height of its own track. A finger drags it by its cap, and slows as it slides sideways; from the rest it scrolls |
| A bar | as a knob, from anywhere on it; a tap on the number types |
| Fine | Shift, Ctrl or Cmd: a tenth |
| Wheel | only a focused knob; a notch is one arrow step, and one of less than 40 px takes several |
| Arrows | 1/100 of the travel, Shift 1/1000, Page Up and Down 1/10; a stepped one goes a step, or a tenth of the range |
| Home, End | the ends |
| Delete, Backspace, double-click, double-tap | the default |
| Enter, or the number | type: `1.5k`, `1,5`; ms and s take each other, Hz and kHz too. Enter or leaving keeps, Escape does not. Enter on text that is no number leaves the box open |
| Escape during a drag | the value from before it |

`rules.js` has these as pure functions, the acts that say when `input` and
`change` are heard among them, and `draw.js` the drawing as a list of
circles, arcs and lines. `cases.json` holds the cases both must pass, for
another front end to pass too.

```
node knob/check.mjs       # the cases
node knob/knobtest.mjs    # chromium, firefox, webkit if installed; needs playwright
```

## For GTK4

`gtk/` is the same knob in C++ for gtkmm 4: `Rules` and `Draw` are `rules.js`
and `draw.js`, and `TurnKnob` is the widget, a knob, a fader or a bar. `knobtry` is a
window to try it in. `default` is `home` there, as C++ has the word.

`position` is as on the web. `turnTo` is a person's turn here, and heard as one:
`take` comes before it and `letGo` after.

It has no value above a finger, and no minus and plus beside the box.
A double click is as fast as the desktop's settings say. A value set during an
act that changes nothing is taken when it ends.

```
node knob/gtkcheck.mjs build/knob/gtk/knobanswers [seed]   # against rules.js
build/knob/gtk/knobwidgetcheck                             # needs a display
```
