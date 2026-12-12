# LumaBridge UI (Next.js)

The professional React UI for LumaBridge. Same engine API as the zero-dependency
embedded UI (`ui/embedded/`), with typed models, server-side API proxying and a
component structure you can extend.

## Run locally

```bash
# 1. start the engine (repo root)
./engine/build/lumabridge serve --port 8099

# 2. in another terminal
cd ui/nextjs
npm install
npm run dev        # http://localhost:3100
```

The dev server proxies `/api/*` to the engine (default `http://localhost:8099`,
override with `LUMABRIDGE_API=http://host:port npm run dev`). For production use
the embedded UI — no Node process needed.

## Structure

```
app/page.tsx            workspace + analytics + queue + system tabs
app/globals.css         theme (shared with the embedded UI)
components/
  CompareSlider.tsx     draggable SDR/HDR divider
  SettingsPanel.tsx     pipeline settings (target, enhancer, backend)
  ScopesGrid.tsx        canvas scopes (histogram, waveform, parade,
                        vectorscope, CIE 1931, PQ histogram)
  JobList.tsx           live job queue
lib/
  api.ts                engine REST client + analytics JSON types
  scopes.ts             canvas renderers (no chart dependencies)
```

No chart library — every scope is drawn on canvas directly from the engine's
analytics JSON (`schema: lumabridge.analytics/1`).
