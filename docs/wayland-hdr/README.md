# Wayland HDR technical documentation

Open `Kodi-Technical-Documentation.html` in a browser. It's a single file that works offline, with navigation and search.

- `markdown/` holds the chapters.
- `docs-manifest.json` sets the chapter order and titles.
- `tools/` builds the HTML. It needs Python 3 with the `Markdown` and `beautifulsoup4` packages, and Graphviz for the diagrams.

To rebuild after editing a chapter:

```sh
python3 tools/build_site.py --root .
```
