# Wallpaper from an Immich album: the plan

The design: `2026-12-25-immich-wallpaper-design.md`. One branch, `feature/immich-wallpaper`, one pull request. Each step ends
with its tests passing; nothing is committed before the owner says so.

## 1. The service

1. `wallpaper.c`: `wallpaper_save_album()`, the same as `wallpaper_save()` under an album picture's own limits (8,294,400
   pixels, 8192 a side, 8 MB, at least 640×360 once cut); `load()` takes either. A phone's picture keeps its limits.
2. `immich.c`, `immich.h`:
   - `immich_link()`: the server and the key or slug out of a pasted text;
   - `immich_step()`, `immich_due()`: which place is next, and whether a change is due;
   - a job on a worker (`shared-links/me`, `timeline/buckets`, `timeline/bucket`, `thumbnail`), its answer taken up on the
     loop;
   - `immich_use()`, `immich_next()`, `immich_forget()`, `immich_album()`, `immich_start()`, `immich_seen()`.
3. `service/test/immich_test.c` against a stand-in server (`http_server.h`, as `emby_test.c` has).

## 2. The phone page, the routes, Settings over other apps

1. `keys.c`: the second form on the wallpaper's page (field `immichLink`), its hook `wallpaper_album`, the answer as a page.
2. `api.c`: `album` in `/api/wallpaper`, `wallpaperAlbum` in `/api/apps`, `{"next": true}`; removing forgets the album.
3. `settings.c`: the row `wallpaperEvery` (a change of it counts at the next look, within a minute).
4. `parts.c`: a phone's picture forgets the album; the page being open holds changes back; Home+ in front is `immich_seen()`.
5. `keys_test.c`, `settings_test.c`, `test/immich.test.js`.

## 3. The launcher

1. `home.h`, `wallpaper.c`: `S.wall_album`, `S.wall_from_album`, `S.wall_minutes`, `S.wall_next`; the sheet, Next Picture
   (`TAG_WALL_NEXT`: the new picture itself comes by the `wallpaper` event), apps asked again only when a wallpaper comes
   or goes.
2. `settings.c`, `actions.c`, `results.c`, `apps.c`, `accounts.c`: the row New Picture, its steps, the QR code's sheet.
3. `native/test/state_test.c`.

## 4. Against real servers

The service built for this Mac, two Immich servers in Docker, the phone's form posted as a browser posts it: every kind of
link, every landscape photo in turn, previews in WebP (2.7.5) and JPEG XL (4.0.1), an edited photo, a server stopped and
started. What's found goes into the design's "Tried". Then the containers, volumes, network and the three images go.

## 5. Screens, languages, notes

1. The harness: a stand-in Immich, and scenes `wallpaper-album-saved`, `-every`, `-sheet`, `-next`, `-away`, `-xl`
   and `wallpaper-album`; the page itself in a browser at a phone's size.
2. The fifteen languages, then the width check.
3. `README.md`, `CLAUDE.md`, `docs/ARCHITECTURE.md`.

## 6. Every check

`tools/test.sh` service, native, qml, screens (in parts), native again, package, bus; then a review by someone who hasn't
seen the code.
