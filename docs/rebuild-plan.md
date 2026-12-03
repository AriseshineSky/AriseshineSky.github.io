# Rebuild plan: replace Jekyll/Chirpy with a hand-built JS + CSS static site

Goal: learn HTML/CSS/JS from zero by **owning the whole pipeline** of
<https://kakeyaconjecture.top>, and drop the Ruby/Jekyll/Chirpy stack.

## 0. Current state (measured, not guessed)

| Item | Value |
| --- | --- |
| Posts | 40 files in `_posts/` (38 real posts + `template.md`, `Shell_Script_Review.md`), ~37.6k words |
| Source notes | `pi-notes/` (12), `turbo-notes/` (7 + examples), `python-notes/` (2) → 5.6k words |
| Code fences | ~420 blocks, ruby-heavy; languages: ruby, console, liquid, python, text, bash, yaml, mermaid, html, javascript, fish, java, ini, markdown |
| Images in posts | **none** (`![](...)` and `<img src="...png">` both zero) → no media pipeline needed |
| Markdown extensions | `mermaid`, `sequence`, `mindmap`, `flow`, `mathjax` front-matter flags (18–20 posts each); no footnotes, no kramdown IAL (`{: .class}`) |
| Liquid in content | 2 files (the Liquid tutorial posts) — need `{% raw %}` handling or a rewrite |
| Built output | 674 `index.html` total, of which **533 are legacy redirect stubs** → ~141 real pages |
| Archive URL shapes | `/`, `/page2/`–`/page4/`, `/posts/<slug>/`, `/archives/`, `/categories/`, `/categories/<name>/`, `/tags/`, `/tags/<name>/`, `/<tab>/`, `/pi-notes/...`, `/python-notes/...`, `/turbo-notes/...`, `/search/`, `/404.html`, `/feed.xml`, `/atom.xml` |
| Legacy URLs | `/:year/:month/:day/:slug/` (+ unpadded variants), `/page:num/`, `/wiki/*`, `/fragments/*`, 896 deleted-post slugs, all currently → `/archives/` |
| Features | giscus comments, Google Analytics `G-DSMEG9N3BH`, PWA (manifest + `sw.min.js`), dark mode, TOC, local search, RSS, sitemap, custom domain via `CNAME` |
| Deploy | GitHub Actions → `jekyll b` → `upload-pages-artifact` → `deploy-pages` (Ruby 3.4) |

## 1. Non-goals

- No framework (no React/Vue/Astro/11ty). The point is to write it.
- No redesign at the same time. Look-and-feel parity first, later polish.
- No new content until the pipeline is stable.
- Master (the live site) stays deployable at every commit. All work on `v2`.

## 1b. Decisions locked (2026-10-21)

1. **Route:** self-built Node build script + hand-written HTML/CSS/JS. No SSG, no framework.
2. **CSS:** hand-written CSS in P1; Tailwind v4 is an optional P8 exercise, not a dependency.
3. **Preview:** local `npm run dev` + downloaded GitHub Actions artifact. No extra repo, no
   extra hosting, no `/v2/` sub-path deploy.
4. **No implementation until the plan is reviewed** — this document is the deliverable of this step.

## 2. Target architecture

```
content/posts/*.md            git mv from _posts/ (filenames + front matter unchanged)
content/pages/*.md            about, gitlab-learning, pi-learning, turbo-learning
content/notes/**              pi-notes/, python-notes/, turbo-notes/ (source material)
data/legacy-wiki.yml          git mv from _data/legacy_wiki.yml
data/deleted-posts.yml        git mv from _data/deleted_posts.yml
layouts/*.mjs                 base, home, post, list, taxonomy, redirect — plain template literals
src/css/{tokens,base,layout,components/*,themes}.css
src/js/{main,theme,toc,search,copy-code,diagrams,pwa}.js
public/{CNAME,robots.txt,favicon.ico,assets/**}
build.mjs                     the whole generator, ~600–900 lines of readable Node
dist/                         build output, gitignored, uploaded to Pages
```

Dependencies — small, readable, each one a lesson: `gray-matter` (front matter),
`markdown-it` + `markdown-it-anchor`, `highlight.js`, `js-yaml`, `fast-glob`.
No bundler, no TypeScript, no PostCSS.

Templates are JS functions returning template-literal strings — that is the "Liquid
replacement", learned as ordinary JavaScript.

## 3. URL parity contract (do not break)

Automated guard: snapshot every URL in the current `_site/` into
`tools/url-snapshot.txt`, then a `npm run check:urls` script that crawls `dist/` and
diffs the two lists. This is phase 6's acceptance test and doubles as a link checker.
Every URL that returns 200 today must return 200 (or a meta-refresh stub) after cutover.

## 4. Feature → skill matrix (what each phase teaches)

| Feature | Built with | Skills |
| --- | --- | --- |
| Design tokens, spacing, color | CSS custom properties | variables, scope, `prefers-color-scheme` |
| Page shell: sidebar, topbar, post grid | CSS Grid + Flexbox | layout, `minmax`, `clamp`, logical properties |
| Responsive / breakpoints | media + container queries | mobile-first thinking |
| Dark mode toggle | `data-mode` attr + `localStorage` + `matchMedia` | DOM, events, storage, FOUC avoidance |
| Typography, code blocks, tables | plain CSS | cascade, specificity, `@layer`, `:has()` |
| Post generation | Node `fs`, `path`, `gray-matter`, `markdown-it` | ESM, modules, async/await, data shapes |
| Syntax highlighting | `highlight.js` | string building, escaping, security |
| Archives / categories / tags / pagination | build-time grouping | `Map`, `Set`, sorting, date math |
| feed.xml / sitemap.xml / robots.txt | string templates | XML, `Intl.DateTimeFormat` |
| Search | build-time JSON index + `fetch` + filter + keyboard nav | fetch, arrays, ARIA, debounce |
| TOC + scroll spy | build-time headings + `IntersectionObserver` | observers, throttling |
| Copy-code button | event delegation + Clipboard API | EventTarget, async |
| Mermaid / sequence / mindmap | dynamic `import()` only if fence present | code splitting, lazy work |
| MathJax | conditional script injection on `mathjax: true` | script lifecycle |
| PWA | manifest + service worker | SW lifecycle, cache strategies, offline |
| giscus + GA | script injection, theme sync | third-party embeds, CSP awareness |
| 533+ legacy redirects | generated stubs from `data/*.yml` | data-driven codegen, scale |
| Link/URL parity checker | own crawler over `dist/` | regexp-free parsing, recursion, sets |

## 5. Phases (each one ships a deployable artifact)

**P0 — Skeleton & safety net (1 evening).**
`git switch -c v2`; `npm init`; `build.mjs` that copies `public/` → `dist/` and renders
one hard-coded page; `tools/dev-server.mjs` — your own tiny static server on Node's `http`
module with live reload (no dependency, good first JS exercise); npm scripts `dev`/`build`;
GitHub Actions job building `dist/` on `v2` (artifact only, no deploy).
Acceptance: `npm run build` → `dist/index.html`; `npm run dev` serves it on
`http://127.0.0.1:4321`; master untouched.

Frozen npm script contract (used by every later phase):

```json
{
  "dev": "node build.mjs --watch & node tools/dev-server.mjs",
  "build": "node build.mjs",
  "test": "node build.mjs && node tools/check-urls.mjs && node tools/check-html.mjs"
}
```

**P1 — CSS shell, content-free (1–2 weeks, CSS focus).**
Hand-write tokens/base/layout/components, static sidebar + topbar + article frame,
dark mode via `prefers-color-scheme` (no JS yet), responsive at 3 breakpoints.
Acceptance: hand-written `about` page looks acceptable side-by-side with the live site at
360/768/1280 px; zero CSS libraries.

**P2 — Content pipeline (1–2 weeks, Node focus).**
`git mv _posts content/posts`; parse front matter; render Markdown; highlight code;
home page list + `/posts/<slug>/`; `/page2..4/` pagination.
Acceptance: all 38 posts render; diff a rendered post's text against today's page; no
Liquid or kramdown residue in output.

**P3 — Taxonomy & feeds (1 week).**
`/archives/`, `/categories/*`, `/tags/*`, `/search/` shell, `feed.xml`, `atom.xml`,
`sitemap.xml`, `robots.txt`, `/404.html`.
Acceptance: URL list of §3 minus legacy stubs matches; sitemap validates.

**P4 — Browser JS (1–2 weeks, JS focus).**
Theme toggle with persistence, TOC scroll-spy, copy-code, search index + client search.
Acceptance: works with JS disabled except progressive enhancements; keyboard-only usable;
no console errors; Lighthouse a11y ≥ 95.

**P5 — Parity extras (1 week).**
giscus, GA, mermaid/sequence/mindmap runtime rendering, MathJax on demand, PWA manifest +
service worker, `<html lang="zh-CN">`.
Acceptance: comments visible on a post; diagrams render; offline reload serves shell.

**P6 — Redirects & cutover prep (1 week).**
Generate all 533+ legacy stubs from `data/*.yml` (+ `/:year/:month/:day/:slug/` family),
canonical tags, `npm run check:urls` green, Lighthouse perf ≥ 90.
Acceptance: snapshot diff empty.

**P7 — Cutover (1 evening).**
Tag the Jekyll setup (`git tag jekyll-final`), swap the workflow to Node + `deploy-pages`,
merge `v2` → `master`, watch GA for 404 noise for 48h, submit the sitemap.
Rollback = redeploy `jekyll-final`.

**P8 — Optional: Tailwind v4.**
Only after P1, as a deliberate exercise: you will be able to explain exactly what
`@layer`, preflight and the cascade do, which makes Tailwind a tool instead of magic.

## 6. Quality gates in CI

1. `npm run build` fails on: missing `title`/`date`, duplicate slugs, unresolved internal links.
2. `npm run check:urls` (parity + broken-link check).
3. `npm run check:html` — validate no unclosed tags via a tiny parser or `html-validate`.
4. Lighthouse CI budget: perf/a11y/SEO ≥ 90 on home + one post.
5. No `_site/`, `dist/` or `node_modules` in git.

## 7. Risks

| Risk | Mitigation |
| --- | --- |
| Writing an SSG takes longer than expected | Freeze features; migrate content unchanged; ship phase by phase |
| Breaking SEO / 1000+ legacy URLs | URL snapshot diff in CI; old site stays live until P7 |
| Only one Pages site per repo | Decided: preview locally via `npm run dev`, plus the CI artifact uploaded on every `v2` push (downloadable from the Actions run). Old site stays live on the custom domain until P7 |
| GA 404 noise if redirects regress | Redirect count assertion in CI (533 today) |
| Losing authoring comfort (front matter, `{% post_url %}`) | Keep front-matter schema; replace `post_url` with a build-time check by slug |
| Scope creep into a redesign | Parity first; visual redesign becomes P9 |

## 8. What gets deleted at cutover

`Gemfile`, `Gemfile.lock`, `.ruby-version`, `.ruby-lsp/`, `.bundle/`, `_config.yml`,
`_plugins/`, `_data/` (moved to `data/`), `_tabs/`, `_posts/` (moved), `_site/`,
`.jekyll-cache/`, `tools/run.sh`, `tools/test.sh` → replaced by `npm run dev|build|test`.
Kept: `CNAME` (must land in `dist/`), `LICENSE`, content.

## 9. Review checklist for this plan

- [ ] Phase order matches how you want to learn (CSS → Node → browser JS)
- [ ] 6–8 weeks of evenings is a realistic pace
- [ ] You accept keeping the old site live until P7
- [ ] No feature from §0's inventory is missing from P2–P6
- [ ] `docs/rebuild-plan.md` is the only artifact created so far; no code scaffolded

## 10. Definition of done

- `master` deploys a Node-built site; no Ruby in the repo or CI.
- `/` , all 38 posts, 4 tabs, taxonomy pages, search, feed, sitemap return 200.
- All 533 current redirect stubs still resolve; `check:urls` green.
- Comments, analytics, dark mode, TOC, PWA still work.
- Every phase's code was written by hand and can be explained line by line.