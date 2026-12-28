# msupport — AI support agent per product

`msupport` runs one AI support agent per minisim product. Each agent answers
from its product's documentation only: it searches the manuals, quotes the
section it used, can run a small example on the product's own tool in a
sandbox, and files a ticket when the documentation does not answer.

Free tool, Apache-2.0. Version 0.1.1. Python 3; the model is Claude through
the Anthropic SDK (`pip install anthropic`, `ANTHROPIC_API_KEY`).

## Quick start

```sh
python3 tools/msupport.py -list                                   # the products
python3 tools/msupport.py -product msim "How do I write an FST waveform?"
python3 tools/msupport.py -product msim -chat                     # a conversation in the terminal
python3 tools/msupport.py -product msim -search "maxtime"         # retrieval only, no model
python3 tools/msupport.py -serve 8080                             # local web page and JSON API
```

Each product is a JSON file in `support/products/` (title, summary, the
documents to search, edition, related products).

## Status and known gaps

Built and tested against a fake API; not online yet. Answer quality has not
been measured with a real model, and hosting, privacy and ticket routing are
still to be decided. See [docs/SUPPORT.md](../../SUPPORT.md#before-going-online).

## Roadmap

Plan of 2026-12-28 (summary in the [top README](../../../README.md#roadmap)):

- HeliosLM as a model option for the support agents.

## More

- Manual: [docs/SUPPORT.md](../../SUPPORT.md)
- Source: `tools/msupport.py`, `support/products/`
- Tests: `tests/msupport_test.py`
