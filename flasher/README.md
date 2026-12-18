# Stick installer page

`index.html` + `manifest.json` + `firmware/<version>/` + `vendor/` (ESP Web Tools, unmodified). All paths are
relative, so it works at `https://<user>.github.io/<repo>/`. Chrome or Edge on a desktop only (Web Serial).

New firmware: build, then `tools/make-flasher.sh build <version>` and commit `flasher/`.

## Test today (no hosting)
- Mac or Linux: `tools/serve-flasher.sh`, open http://localhost:8765/
- Windows with Node: `node tools\serve-flasher.mjs`
- Windows without anything: `powershell -ExecutionPolicy Bypass -File tools\serve-flasher.ps1`

## Turn on GitHub Pages (owner, later)
1. Settings > Pages > Source: GitHub Actions.
2. Make the repository public (Pages on a private repo needs a paid plan).
3. Actions > Pages > Run workflow (it also runs on pushes to `main` that touch `flasher/`).

The workflow `.github/workflows/pages.yml` never runs on `app-link`.
