# OpenForge Community Asset Packs Repository Template

Publish your own curated, deduplicated `.ofpack` asset bundles with zero server cost using GitHub Releases and `catalog.json`.

## Folder Layout
- `packs/<pack-id>/pack.toml`: Pack metadata (`id`, `name`, `version`, `author`, `license`, `category`) and `[[entry]]` items.
- `.github/workflows/build-packs.yml`: Validates every pack via `tools/openforge_pack.py`, generates Zstd `.ofpack` archives + `catalog.json`, and uploads them cleanly.
- Drop resulting `.ofpack` files (or `catalog.json`) into `OpenForge_data/packs/` to browse and use them in OpenForge — shared chunks are automatically deduplicated in `OpenForge_data/cache/shared.ofti` + `shared.oftp`, and placed items bake natively into vanilla CE v609 `.map` files!
