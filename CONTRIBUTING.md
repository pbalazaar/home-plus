# Contributing to Home+

Thanks for helping with Home+. Most people install a release: the `.ipk` on the [Releases](../../releases) page. This page is for building Home+ yourself, testing a change and sending it in.

## Where to start

You don't need to build anything to help:

- **A compatibility report** from your TV, working or not ([the form](https://github.com/pbalazaar/home-plus/issues/new?template=compatibility.yml)). They fill in [COMPATIBILITY.md](COMPATIBILITY.md), and they're what tells other owners whether Home+ will work for them.
- **Translations**: report a wrong line ([the form](https://github.com/pbalazaar/home-plus/issues/new?template=translation.yml)), fix wording in `native/assets/locales/<tag>.json`, or check a whole draft language; see [TRANSLATING.md](TRANSLATING.md).
- **The README**: a question it didn't answer for you, or a step that didn't match what you saw.
- **Issues labelled [`good first issue`](https://github.com/pbalazaar/home-plus/labels/good%20first%20issue)**: each says which files to change and how to check the change.

Many changes can be made and checked without a TV: the desktop preview runs the real service and renders the launcher on Linux (see [Testing](#testing)).

Response times vary; there is no guaranteed response time.

## The pieces

- `native/`: the launcher, in C. SDL2 for the window and the remote, and Home+'s own OpenGL ES 2 renderer (`src/render.c`).
- `service/`: the background service, in C. It runs as root on the TV, lists and opens apps, and talks to Stremio, Trakt, Jellyfin, Plex, Emby and TMDB. The launcher reaches it over a local HTTP API.
- `init.d/`: the boot script.
- `tools/`: building, packaging and installing, and the desktop preview (`tools/native-preview/`), which runs the real service on a stand-in for webOS and renders the launcher on a Linux desktop.
- `service/test/` and `test/`: the service's tests, in C and in Node.

Every text Home+ shows is looked up by its English, so that it can be shown in another language. A new text goes through the lookup where it's written:

- in the launcher, `T("Home Button")`. A text kept in a table or a macro is marked `TN("Remote")` and looked up where it's drawn, `T(CATS[i].name)` (`native/src/lang.h`);
- in the service, `tr("Home Button")`. A text with placeholders is filled with `lang_fmt_dup(tr("Resuming “%s”"), title)`, which the caller frees. `tn("Picture Mode")` marks a text in a table, and an error the screen will say is made with `problem("Release check returned HTTP %d", status)` (`service/src/lang.h`);
- in the Control Center over other apps, `view.tr("Settings")` (`native/qml`).

A sentence is one text, not pieces put together, and a placeholder holds only a name or a number from elsewhere: an app, a title, a version. Names that are the same in every language (Home+, Stremio, Plex) aren't texts. A language is one file, `native/assets/locales/<tag>.json`, with the English text as each entry's key; see [TRANSLATING.md](TRANSLATING.md) for wording rules and how to check or review a translation.

What the TV allows:

- **The launcher** is a 32-bit ARM program that uses the TV's own SDL: 2.0.14 on the C3, down to 2.0.5 on webOS 4. It's compiled against SDL 2.0.14's headers (`native/third_party/SDL2`). The package check turns away a launcher that calls an SDL function 2.0.14 doesn't have, and CI's compatibility check one that an older TV's SDL doesn't. LG's additions to SDL are looked up while running, the way `input.c` finds `SDL_webOSCursorVisibility`.
- **The service** is a 32-bit ARM program too, in C. It uses only libraries that every supported TV has (libluna-service2, GLib, zlib and the C library, as webOS 4 has them), and the package check turns away one that needs another library or a newer C library. OpenSSL 3 is linked into it, as the TVs' own differ from one webOS to another, with the certificates it trusts in `service/cacert.pem`. It needs no Node on the TV.
- **The GPU and CPU** are shared with the TV's own apps, and often with PicCap and HyperHDR. Keep the launcher's use of them low.

## Building

The launcher and the service are built with the webOS TV toolchain, [openlgtv/buildroot-nc4](https://github.com/openlgtv/buildroot-nc4), which runs on Linux. Docker brings it to macOS and Windows.

**macOS or Linux, with Docker** (Intel or Apple Silicon):

```sh
tools/docker-build.sh       # -> dist/com.github.pbalazaar.homeplus_<version>_all.ipk
```

**Linux, without Docker:** download `arm-webos-linux-gnueabi_sdk-buildroot-x86_64.tar.gz` (or `-aarch64.tar.gz` on an ARM machine) from the toolchain's [releases](https://github.com/openlgtv/buildroot-nc4/releases). `docker/Dockerfile` names the release Home+ uses, and `docker/toolchain.sha256` has its files' checksums (`sha256sum -c`). Unpack it, run its `relocate-sdk.sh` once, then, with `make` and Node 16 or newer:

```sh
WEBOS_SDK=/path/to/arm-webos-linux-gnueabi_sdk-buildroot tools/build-release.sh
```

**Windows:** use WSL 2, which runs Linux inside Windows. The toolchain doesn't run on Windows itself.

1. In PowerShell, run `wsl --install`. It installs Ubuntu. Restart when it asks.
2. In Ubuntu, run `sudo apt install git make nodejs python3`.
3. Clone Home+ into your Ubuntu home folder (`~`), not under `/mnt/c`. It's much faster there, and the files keep their Linux permissions.
4. Build as on Linux, either way:
   - with Docker: install Docker Desktop and turn on its WSL integration for Ubuntu (Settings → Resources → WSL integration);
   - with the toolchain, without Docker.

## Trying it on a TV

- **From macOS, Linux or WSL:** `tools/install.sh <tv-ip>` copies the package to the TV over SSH (as root, which the Homebrew Channel provides), installs it, sets up the service's root access and opens Home+.
- **From any computer:** install `dist/*.ipk` with [webOS Dev Manager](https://github.com/webosbrew/dev-manager-desktop), then open Home+. It sets up its root access on its first start.

The logs are in the README's [Troubleshooting](README.md#troubleshooting).

## Testing

```sh
tools/test.sh               # the service's tests: its C tests, also under ASan and UBSan, and its HTTP API (a few minutes)
tools/test.sh native        # the launcher's own tests, as they are and under ASan and UBSan; translations measured (under a minute)
tools/test.sh screens       # renders every launcher screen and checks it (about 6 minutes)
tools/test.sh qml           # loads the Control Center's QML and drives it, as LG's compositor would
tools/test.sh package       # builds the .ipk and checks it
tools/test.sh bus           # runs that .ipk's service, the TV's own program, on webOS's own bus, both emulated (seconds)
tools/test.sh all           # all six
```

- **The service's tests** are its own, in C (`service/test/`: `make -C service test`, and `make -C service sanitize` under AddressSanitizer and UBSan), and those in `test/`, on Node 22's test runner or newer, which start the built service on a stand-in webOS and talk to it over HTTP. `make -C service` builds it for your computer, with a C compiler and OpenSSL 3's and zlib's headers (`libssl-dev`, `zlib1g-dev` and `pkg-config` on Debian and Ubuntu; Homebrew's `openssl@3` on a Mac). It runs on Linux and macOS, not on Windows: use WSL there. `tools/test.sh` runs all of them, in Docker where Node or OpenSSL 3 is missing. Everything the service talks to (TMDB, Jellyfin, Plex, Emby, Immich, Stremio, Stremio Origin, YouTube, the TV) is mocked, so they need no network and no TV.
- **The Control Center over other apps** is QML that LG's compositor runs (`native/qml`), and the TV keeps no log of its errors. `tools/test.sh qml` loads it on Qt's own QML runtime, with stand-ins for LG's modules (`tools/qml-check/stubs`), opens it with sample controls and goes through it as the remote would; any QML error fails it.
- **The screens** are rendered on a Linux desktop with Mesa. Elsewhere, `tools/test.sh` renders them in Docker. The check makes sure that every screen was drawn, at 1920×1080, that it isn't blank, and that it isn't just the home screen again. Look at them as well: they're in `build/screens/`.
  - For a new screen, add a `shot` line to `tools/native-preview/run.sh`: the keys to press, and when to take the picture.
  - `tools/native-preview/run.sh` on its own updates the screenshots in `preview/`.
- **Texts.** `node tools/locales.mjs check` runs with the service's tests. It fails on a text handed to the screen without a lookup, and on a language's file that Home+ couldn't use.
  - `HOMEPLUS_PREVIEW_LANGUAGE=qps tools/test.sh screens` renders the screens in a test language: every text of Home+'s in brackets, accented and a third longer. A text nobody marked shows without brackets, and one too long for its place shows cut.
  - A run of the screens in English also writes `native/test/text-places.tsv`: where each text is drawn, with its font, its size and the room it has. The run fails if an English text had to be cut. Commit the file when it changes. `tools/test.sh native` then measures every translation in those places, by the launcher's own layout (`native/test/text_width.c`).
- **The package check** makes sure that:
  - the `.ipk` has everything the TV needs;
  - the versions agree;
  - nothing private ships (a local config can hold sign-ins);
  - the launcher and the service are 32-bit ARM, the launcher calls only SDL functions the TV has, and the service needs only libraries the TVs have.

CI runs all of it on every pull request, except the screens:

- the service's tests (`service/test/` and `test/`), its C tests also under AddressSanitizer and UBSan, on Linux, and on Windows those of the languages' files and of the Control Center's sizes and words;
- the launcher's own tests (`native/test/`), as they are and under AddressSanitizer and UBSan, every translation measured where it's drawn, and the Control Center's QML, loaded and driven;
- the package, its service run on webOS's own bus, and its compatibility: [webOSbrew's checker](https://github.com/webosbrew/dev-toolbox-cli) against LG's firmware from webOS 4 (2018) on (`VERIFY_FW` in `ci.yml`). Its table is the job's summary.

The screens are rendered on a desktop instead (`tools/test.sh screens`): in CI they took most of the run, and Mesa under Xvfb isn't the TV's GPU.

**A real TV** is the only way to check the luna calls, the remote, how the launcher looks on the panel and how smoothly it runs. If you changed one of those and couldn't try it on a TV, say so in the pull request.

## Pull requests

- Keep each pull request to one change, and say what it changes and why.
- Match the code around it: its names and its comments. C is gnu11 and builds without warnings; the service's keeps the rules of [How the C is written](docs/plans/2026-12-21-native-service-design.md#how-the-c-is-written).
- Add or update the service's tests, or a preview scene for a new screen.
- A text the screen shows goes through the lookup (see [The pieces](#the-pieces)).
- For a change you can see, add before and after screenshots.
- Leave the version alone: it changes when a release is made.

## Releases

For maintainers:

1. Set the new version in `native/appinfo.json`, and commit.
2. Tag the commit and push the tag:

   ```sh
   git tag v0.11.0
   git push origin v0.11.0
   ```

   CI builds the package, checks it and runs every test; once all of that has passed, it publishes a release with the `.ipk` attached.
3. Edit the release on GitHub and put a few lines at the top of its notes, above the generated list of pull requests: what's new for someone using Home+, and anything they should do after updating. Thank anyone whose report or change is in it.
