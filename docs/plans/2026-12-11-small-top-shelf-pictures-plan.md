# A picture too small for the Top Shelf, as a card: the plan

The design is [2026-12-11-small-top-shelf-pictures-design.md](2026-12-11-small-top-shelf-pictures-design.md),
approved by the owner on 2026-12-11. One pull request, in these steps; each ends with what shows that it works.

1. **`native/src/picture.c` and its test.** `picture_small()` (is it?), `picture_card()` (where the card goes),
   `picture_soft()` (the blurred copy) and `prepare_picture()` (the worker's hook). The shrinking and the blur are
   `icon.c`'s: `cover_base()` is no longer static. In the Makefile, `picture.c` goes into `SRC`, and
   `picture-test` into `test`. *`tools/test.sh native` passes.*
2. **The copy gets to the screen's side.** `soft` in `Tex`, freed with it (`render.h`, `render.c`);
   `net_prepare(TAG_RAIL_BG, prepare_picture)` (`main.c`); the upload (`results.c`). *Stepping through titles over
   and over, the number of textures doesn't grow (`perf.c`'s memory line).*
3. **The card.** In `shelf.c`: `draw_pic()` draws the copy where there is one; `draw_shelf_art()` draws the card
   where it draws an app's large tile, and the two share how they leave. In `render.c`, `r_cover_middle()`: a
   picture's middle, where `r_cover()` keeps more of its top. *Seen in the preview.*
4. **The scenes.** Two 380×215 pictures with fine detail (`make-assets.py`), titles that have them
   (`HOMEPLUS_PREVIEW_RECOMMENDATIONS=small` in `harness.js`), two scenes (`run.sh`) and their check
   (`check-screens.py`). *The check fails on main's launcher and passes on this one.*
5. **The notes.** `CLAUDE.md`, and the README's paragraph on apps' own recommendations.
6. **The rest of the checks.** Every scene before and after (`compare-screens.py`), the service's tests, the
   package, and a trial merge with pull request 101, which changes some of the same files. *Then the pull
   request.*
