# The guide: "What does this mean?"

Plain-language explanations of every reading, check and trouble code, for people who are not
mechanics. The device's page and Glovebox both show them, and both work offline: nothing is sent
anywhere to produce an explanation, and the same figures always give the same answer.

| File | What |
| --- | --- |
| `build_guide.py` | The guide's text, written as Python so it can carry comments. **Edit this.** |
| `guide.json` | Generated from it. |
| `guide.js` | Turns the guide and one drive's figures into an explanation. Shared word for word by the device page and Glovebox. |
| `test_guide.js` | Tests: run `node knowledge/test_guide.js`. |

After editing, run `python3 knowledge/build_guide.py`. It writes `guide.json` and copies it and
`guide.js` to `firmware/web/`, where the device serves them. CI fails if the copies are stale.
Glovebox carries a copy of `guide.json` as `wwwroot/defaults/canary_guide.json`, and a C# port of
`guide.js` in `Logic/Canary/CanaryGuide.cs` (its report is built and printed on the server). Copy
`guide.json` over when the guide changes; a change to how explanations are worked out has to be
made in both places.

## What an entry holds

For a **reading**:

- `what`: what it measures, in a sentence or two.
- `normal`: the usual range in metric (`lo`, `hi`), which of a drive's figures to compare
  (`basis`: `max`, `min`, `avg` or `absmax`), the condition the range assumes in words (`when`),
  and `gate: "warm"` when the range only means something on a warm engine.
- `high` and `low`: what a figure on that side means, the likely causes with the most common
  first, what to check first in order, and `urgency` when it should not wait.
- `ref`: share another entry (all six cylinders share one).

For a **check** (keyed by its id in the profiles, which already hold its causes): `first`, the
order to look in, and `urgency`: `now`, `soon` or `watch`.

For a **trouble code**: `causes` and `check`, and `urgency`.

Figures with a unit inside a sentence are written as plain text here (`113 °C`, `4 to 6 bar`). The
build turns them into `{113|°C}` so the pages show them in the reader's units.

## Writing for the guide

- **Say what is typical, not what a maker's manual says.** The ranges are typical figures for a
  healthy petrol car. Where a figure depends on the engine, say so.
- **Causes in order of how often they are the answer,** not how dramatic they are.
- **Checks a person can do or ask for:** "Check the coolant level with the engine cold", "Have a
  boost leak test done". Never anything that writes to the car.
- **Short sentences, no abbreviations.** Write "high-pressure fuel pump", not "HPFP".
