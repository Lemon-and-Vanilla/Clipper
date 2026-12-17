# Lumen

Sleek, minimal, dark. Electric blue used sparingly. The personal design system for everything I build with Claude: taskbar widgets, flyouts, the light controller, and small desktop tools.

> **For Claude:** When I say "use Lumen" or "use my design system", build in this style. Copy the CSS variables in the **Quick start** section exactly, follow the rules below, and don't add colors, gradients or fonts that aren't listed here.

---

## 1. Principles

1. **Calm first.** Dark, quiet surfaces with lots of breathing room. The UI stays in the background and the content or control comes first.
2. **One accent, used on purpose.** Electric blue (`accent`) marks what is *on*, *active*, *selected* or *primary*, and nothing else. A widget usually has one main accent moment.
3. **Depth comes from layers, not effects.** Go `bg` → `surface-1` → `surface-2` → `surface-3`. Each step is slightly lighter. Use no gradients, no glassmorphism and no neon glow.
4. **Soft and rounded, not bubbly.** Panels use 6px corners, buttons 4px, and toggles and sliders are fully round.
5. **Glanceable.** You should be able to read the key number or state in under a second: a large readout, a clear on/off, a short label.

## 2. Quick start (paste into any widget)

```css
:root {
  /* Surfaces */
  --bg: #0B0D10;
  --surface-1: #13181B;   /* widget panel */
  --surface-2: #1A1F24;   /* inner cards, inputs, rows */
  --surface-3: #232A30;   /* hover, off-tracks */
  --border: #2A3038;      /* hairlines */
  --border-strong: #636D7A;

  /* Text */
  --text: #E8ECF1;
  --text-muted: #9AA4B2;
  --text-subtle: #7D8794;

  /* Accent */
  --accent: #204454;
  --accent-hover: #2B5D77;
  --accent-soft: #3C7CA124;
  --on-accent: #E6F6FF;

  /* Status */
  --success: #3DDC97;
  --warning: #FFB547;
  --danger: #FF6B78;

  /* Light controller only */
  --light-warm: #FFC978;
  --light-cool: #CFE8FF;

  /* Type */
  --font-sans: "Montserrat", "Segoe UI Variable", "Segoe UI", system-ui, sans-serif;
  --font-mono: "JetBrains Mono", "Cascadia Mono", ui-monospace, monospace;

  /* Spacing (4px grid) */
  --space-1: 4px; --space-2: 8px; --space-3: 12px;
  --space-4: 16px; --space-6: 24px; --space-8: 32px;

  /* Radius */
  --radius-sm: 2px; --radius-md: 4px; --radius-lg: 6px; --radius-full: 9999px;

  /* Elevation */
  --shadow-panel: 0 16px 40px rgba(0,0,0,.5), 0 0 0 1px rgba(255,255,255,.04);
  --shadow-raised: 0 2px 8px rgba(0,0,0,.35);
  --focus-ring: 0 0 0 2px #13161B, 0 0 0 4px #597F88;

  /* Motion */
  --ease: cubic-bezier(.2, .8, .2, 1);
  --dur-fast: 120ms; --dur: 180ms; --dur-slow: 260ms;
}

body {
  margin: 0;
  background: var(--bg);
  color: var(--text);
  font: 400 14px/20px var(--font-sans);
  -webkit-font-smoothing: antialiased;
}
```

Load Montserrat from Google Fonts (`family=Montserrat:wght@400;500;600`). If it can't load, the stack falls back to Segoe UI Variable on Windows.

## 3. Color

| Token | Use it for | Never |
| --- | --- | --- |
| `bg` | Page or backdrop behind a widget | Panels |
| `surface-1` | The widget panel itself | |
| `surface-2` | Rows, inner cards, inputs | Stacking more than two layers deep |
| `surface-3` | Hover, pressed, off-state tracks | Text background (subtle text fails here) |
| `accent` | On / active / selected / primary action / focus | Decoration, large backgrounds, headings |
| `accent-soft` | Selected row or "on" tile background | |
| `success` `warning` `danger` | Small status dots and short labels | Big fills |
| `light-warm` `light-cool` | Color-temperature slider ends, live light preview swatch | Any UI chrome |

- Text goes on `surface-1` or `surface-2`. `text` and `text-muted` pass contrast on every surface. `text-subtle` doesn't pass on `surface-3`.
- Mark status with a dot *and* a word ("Online", "Offline"), so you never depend on color alone.
- For a light's actual color (RGB bulbs), show it as a swatch or a soft 8px glow around the device icon. That is the one place real-world color comes in.

## 4. Typography

Montserrat for everything. Use JetBrains Mono only for technical values (IPs, hex codes, CPU %). For big readouts, use Montserrat with `font-variant-numeric: tabular-nums` so numbers don't jiggle as they change.

| Style | Size / line | Weight | Use |
| --- | --- | --- | --- |
| `display` | 32 / 36 | 600, -0.02em | The one big number: brightness "72%", temperature, time |
| `title` | 17 / 22 | 600 | Widget title, room name |
| `body` | 14 / 20 | 400 | Default text |
| `label` | 13 / 18 | 500 | Control labels, button text |
| `caption` | 12 / 16 | 500 | Units, secondary info, timestamps |
| `overline` | 11 / 14 | 600, +0.06em, UPPERCASE | Section headers inside a panel ("SCENES") |

Use sentence case everywhere except overlines. Keep labels short: "Brightness", not "Adjust brightness level".

## 5. Layout and sizes

- **4px grid.** All spacing comes from `space-*`.
- **Taskbar flyout or widget:** 320–360px wide, `surface-1`, `radius-lg`, `shadow-panel`, `space-4` padding. It opens anchored to the taskbar with an 8px gap.
- **Light controller:** 360–420px wide, `space-6` padding. Put the readout at the top, then the main control, then scenes, then devices.
- **Rows:** 44px minimum height (touch-friendly), `space-3` horizontal padding, `radius-md`.
- **Section spacing:** `space-4` between groups. Use an `overline` header instead of a divider when you can.
- Panel structure: **Header** (title + one icon button on the right) → **Hero** (big readout or main control) → **Sections** → optional **Footer** (subtle link or timestamp).

## 6. Components

**Toggle switch.** 40×24 track, `radius-full`. Off: `surface-3` track, `text-muted` thumb. On: `accent` track, `#FFFFFF` thumb. The thumb slides over `dur` with `ease`.

**Slider.** 6px track, `radius-full`. Empty track is `surface-3`, filled range is `accent`, the thumb is an 18px white circle with `shadow-raised`. Show the value as a `caption` on the right, or in the hero readout while dragging. A color-temperature slider uses a `light-warm` → `light-cool` track instead of accent.

**Buttons.**
- Primary: `accent` fill, `on-accent` text, `radius-md`, 36px tall, `label` style. Only one per view.
- Secondary: `surface-2` fill, `text` color, hover `surface-3`.
- Ghost / icon: transparent, `text-muted` icon, hover `surface-2`. Use 32×32 for icon buttons.

**Tile (quick toggle).** Square-ish `surface-2` card, `radius-md`, icon + label. On: `accent-soft` background, `accent` icon. This is the main pattern for lights, scenes and devices.

**Segmented control.** `surface-2` track. The selected segment is `surface-3` with `text`, and the rest are `text-muted`.

**List row.** Icon (20px, `text-muted`) · label (`body`) · value or control on the right. Hover `surface-2`.

**Status dot.** 8px circle in `success` / `warning` / `danger`, always next to a word.

**Inputs.** `surface-2` fill, 1px `border-strong`, `radius-sm`, 36px tall. Focus: `focus-ring`.

## 7. Iconography

Use **Lucide** line icons with a 1.75px stroke, at 20px in rows and 16px inline. The default color is `text-muted`. Icons turn `accent` only when they represent an active state. No filled icons, emoji or multicolor icons.

## 8. Motion

- Hover and press: `dur-fast` (120ms).
- Toggles, tab switches and value changes: `dur` (180ms) with `ease`.
- Flyout open: fade + 8px slide up over `dur-slow`. Close is faster (120ms).
- Respect `prefers-reduced-motion`: turn off slides and keep fades.
- No bouncing, no spinning loaders longer than needed, no looping animation at rest.

## 9. States and accessibility

- Every interactive element gets a visible `focus-ring` on keyboard focus.
- Disabled: 40% opacity, no hover.
- Text contrast is at least 4.5:1, and control outlines at least 3:1 (`border-strong` passes, `border` does not).
- Hit targets are at least 32×32, and 44px for rows.

## 10. Don'ts

- No gradients (except the color-temperature track), glassmorphism/blur, or neon glows.
- No blue-purple "AI" gradients, emoji, or cards with a colored left border.
- No pure black (`#000`) or pure white backgrounds.
- No more than one primary button or one accent "hero" per widget.
- No light theme. Lumen is dark only.


---

## Consuming this system (generated — do not edit)

Every path named below is under `project/` in this design system: read `project/api/tokens.md`, not `api/tokens.md`.

This system ships tokens, no components: take colours, type and fonts from the tokens card below for any page, deck or mock-up; a Slides deck or Design canvas also takes `tokens.json` by file path (that type’s SKILL.md says how). On a Design canvas, also copy `tokens.css` to `project/ds/<folder>/tokens.css` in the call that installs this system, and link it in each artboard that uses this system, right after the `support.js` line and before the system’s other stylesheets: `<link rel="stylesheet" href="ds/<folder>/tokens.css">` (with one `../` in front for each folder the artboard is in).

**Read, per thing:** token values: `api/tokens.md`. After this README, fetch the cards and fonts you need in ONE message as parallel calls — none depends on another.

**Two rules.** Before you use a thing — a component, a token group, an icon, an asset — read its card from the index below; a value you did not read from a card is a guess. `tokens.json`, `manifest.json` and `design-system.json` are sources for tools: hand them over. `SKILL.md` and `artifact-type/` beside them are authoring guidance, not needed to consume the system.

## Index (generated — do not edit)

**Tokens**

- `api/tokens.md` — Every token: surface, text, fill, border, palette, type, spacing, radius, shadow. (8.6k)
