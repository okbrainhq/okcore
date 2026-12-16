# OkCore Web Kit & Hello Demo

Dependency-free vanilla ES module UI kit (`web/`) and responsive Hello demo (`examples/hello/`) built for the first OkCore milestone.

## Owned Files

- `web/ok.css` — Scoped, opt-in CSS tokens, `@layer` architecture, themes, and accessible component styles.
- `web/ok.js` — Reusable ES module with an injected-fetch JSON client, cancellation helpers, and accessible DOM/theme helpers.
- `examples/hello/index.html` — Responsive Hello demo markup (no inline script/style, relative asset references only).
- `examples/hello/app.css` — Demo-specific layout styles built on `web/ok.css` tokens.
- `examples/hello/app.js` — Demo client logic calling `/api/hello` and `/api/status`.
- `tests/test_web.mjs` — Node test suite covering the kit, demo behavior, and static contract checks using mocked `fetch`.

## HTTP Contract

The C backend is expected to serve these static assets only:

| Route | Source File |
| --- | --- |
| `/` and `/index.html` | `examples/hello/index.html` |
| `/app.js` | `examples/hello/app.js` |
| `/app.css` | `examples/hello/app.css` |
| `/ok/ok.css` | `web/ok.css` |
| `/ok/ok.js` | `web/ok.js` |

And expose these JSON endpoints:

- `GET /api/hello?name=...` (`name` UTF-8 <= 80 bytes, defaults to `World` when omitted)
  - Success: `{"message":"Hello, NAME!","version":"0.4.0"}`
  - Error: `{"error":"..."}`
- `GET /api/status`
  - Success: `{"ok":true,"version":"0.4.0"}`

All imports and asset references are relative (`./ok/ok.css`, `./app.css`, `./app.js`, `./ok/ok.js`, `./api/hello`, `./api/status`). All dynamic names and server messages are rendered as plain text via `textContent`.

## Using `web/ok.css`

`web/ok.css` applies **no global resets** to consumers. Opt in by adding `.ok-scope` and `data-ok-theme` to a root element (such as `<html>` or a container `<div>`):

```html
<html lang="en" class="ok-scope" data-ok-theme="ok">
```

CSS layers are ordered for straightforward overriding:

```css
@layer ok.tokens, ok.base, ok.components, ok.utilities;
```

Unlayered consumer CSS or custom theme selectors override tokens cleanly. To add a custom theme, define a new `[data-ok-theme="my-theme"]` block setting `--ok-*` custom properties.

### Built-in Themes & Palette Attribution

1. **Default (`data-ok-theme="ok"`)** — Attributed to the shared **OKDisk / OKPhotos** palette:
   - Background `#191919`, field `#111`, panel `#222`, border `#3a3a3a`, muted `#a3a3a3`, text `#d4d4d4`, bright `#f2f2f2`, amber `#e8c76c`, green `#75efa0`, red `#e07a6c`.
   - Square corners (`0px`) and monospace typography.
2. **Studio (`data-ok-theme="studio"`)** — Attributed to **BreadMix Studio**:
   - Background `#121211`, panel `#232321`, line `#34342f`, text `#f0efec`, accent `#e3a443`.
   - Rounded corners (`5px`) and `system-ui` typography.

## Using `web/ok.js`

Import the module via a relative path (`import { ... } from "./ok/ok.js"`):

- **JSON Client (`createClient`, `OkHttpError`, `safeErrorMessage`)**
  - Accepts an injected `fetch` implementation for testing, optional `baseUrl`, `headers`, `timeoutMs`, and `onExchange(record)` observer.
  - Supports `AbortSignal` cancellation and timeouts, mapping failures into typed `OkHttpError` instances (`kind`: `"http" | "network" | "parse" | "abort" | "timeout"`).
  - Extracts server `{"error":"..."}` safely without exposing raw HTML error pages.
- **Cancellation (`createLatest`)**
  - Aborts any previous in-flight request when a newer request starts.
- **Accessible Helpers**
  - `setText(el, value)` — Plain-text rendering via `textContent`.
  - `setStatus(el, { tone, text, busy })` — Manages `data-ok-tone`, `role` (`status`/`alert`), `aria-live`, and `aria-busy`.
  - `setButtonState(btn, { loading, disabled, label, loadingLabel })` — Manages `disabled`, `aria-disabled`, `aria-busy`, `data-ok-state="loading"`, and label restoration.
  - `setFieldError(input, errorEl, message)` — Toggles `aria-invalid` and preserves existing `aria-describedby` tokens.
  - `bindForm(form, { onSubmit, validate, onBusyChange, cancelPrevious })` — Handles submit prevention, validation, cancellation, and cleanup.
  - `createThemeController({ root, themes, defaultTheme, storage, storageKey })` — Switches `data-ok-theme`, syncs `aria-pressed` on toggle buttons, and persists safely when storage is available.
  - `utf8ByteLength(value)` — Exact UTF-8 byte count using `TextEncoder`.

## Testing

Run the test suite with Node (no `package.json`, external packages, or CLI flags required):

```bash
node tests/test_web.mjs
```

### Verification Scope & Constraints

- `tests/test_web.mjs` validates static asset/CSP hygiene, CSS scoping and palette tokens, all `web/ok.js` helpers, and full `examples/hello/app.js` behavior (boot, submission, plain-text XSS safety, 80 UTF-8 byte validation, error/offline states, request cancellation, theme switching, and request/response inspector) against an injected mock backend.
- Live integration against the real C HTTP server is outside this workspace (the C server and build are implemented in another workspace) and should be exercised once merged.
