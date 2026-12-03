# AGENTS.md

Guidance for AI coding agents working in this repository.

## Project overview

Personal engineering blog **Sky's Notes** (<https://kakeyaconjecture.top>), built with
**Jekyll 4.4** and the **Chirpy theme** (`jekyll-theme-chirpy ~> 7.5`), deployed to GitHub Pages
via GitHub Actions (`.github/workflows/pages-deploy.yml`).

- Repo: `git@github.com:AriseshineSky/AriseshineSky.github.io.git`
- Default branch: `master` (the workflow also accepts `main`)
- Ruby: `3.3.8` (see `.ruby-version`; CI uses 3.4)

## Repository layout

| Path | Purpose |
| --- | --- |
| `_config.yml` | Main site config (title, url, social, comments, collections, defaults) |
| `_posts/` | Published posts, filename format `YYYY-MM-DD-title.md` |
| `_tabs/` | Top navigation pages (about, archives, categories, tags, learning pages) |
| `_data/` | YAML data: `authors.yml`, `contact.yml`, `share.yml`, `legacy_wiki.yml`, `deleted_posts.yml` |
| `_plugins/` | Custom Jekyll plugins (`legacy_redirects.rb`, `posts-lastmod-hook.rb`) |
| `assets/` | Images and static assets (Chirpy starter submodule layout) |
| `tools/` | `run.sh` (serve) and `test.sh` (build + html-proofer) |
| `pi-notes/`, `python-notes/`, `turbo-notes/` | Source notes for learning pages |
| `_site/` | Build output — generated, never edit by hand |
| `.jekyll-cache/`, `.bundle/` | Local caches, generated |

## Local development

### Start the server (dev)

```bash
bundle install          # first time / after Gemfile change
bundle exec jekyll s -l # serve at http://127.0.0.1:4000 with LiveReload
```

Or use the helper script, which adds the standard options:

```bash
bash tools/run.sh              # serve on 127.0.0.1:4000
bash tools/run.sh -H 0.0.0.0   # bind to all interfaces
bash tools/run.sh -p           # production mode (JEKYLL_ENV=production)
```

Useful flags: `-l` LiveReload, `--watch` auto-regenerate, `--drafts` include `_drafts/`,
`--incremental` faster rebuilds, `-P <port>` custom port, `--force_polling` in containers.

Short-lived smoke test without a long-running process:

```bash
timeout 45 bundle exec jekyll s -l --no-watch -P 4123   # verify it binds, then exits
```

### Build and test

```bash
bash tools/test.sh    # production build into _site/ + html-proofer (external links disabled)
```

CI runs the equivalent of:

```bash
JEKYLL_ENV=production bundle exec jekyll b -d "_site"
bundle exec htmlproofer _site --disable-external \
  --ignore-urls "/^http:\/\/127.0.0.1/,/^http:\/\/0.0.0.0/,/^http:\/\/localhost/"
```

## Conventions

- Write posts in Markdown with YAML front matter; layout comes from `_config.yml` defaults
  (`layout: post`, `comments: true`, `toc: true`, `permalink: /posts/:title/`).
- Post filenames must use the `YYYY-MM-DD-title.md` pattern; permalinks are derived from title.
- Chinese content follows the Chinese copywriting guidelines style already used across posts.
- Never edit files in `_site/`, `.jekyll-cache/`, or `vendor/` — they are generated.
- Excluded from the build: `docs`, `tools`, `README.md`, `LICENSE`, `package*.json`.

## Constraints and known issues

- **tmux safety:** treat the user's tmux server as production. Never run `tmux kill-server` /
  `tmux kill-session` / `new-session` against the default socket. Use a private socket for any
  test session.
- `jekyll s` emits a harmless `Conflict: The following destination is shared by multiple files`
  warning for `_site/categories/*/index.html` (jekyll-archives duplicate generation). It does not
  break the build.
- `html-proofer` runs with `--disable-external`; do not add network-dependent checks to CI.
- LiveReload uses port `35729`; ensure it is free when serving.
- Do not commit secrets. `.env*` (except `.env.example`) is gitignored.

## Verification checklist before finishing a task

1. `bundle exec jekyll b` succeeds with no errors.
2. `bash tools/test.sh` passes when content or config changed.
3. Generated output landed in `_site/` as expected (spot-check the affected page).