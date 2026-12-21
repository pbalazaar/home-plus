#!/bin/sh
# Runs Home+'s checks; CI runs all of them but the screens and the bus on every pull request.
#   tools/test.sh            the service's tests: its own (service/test/), as they are and under ASan and UBSan,
#                            then those that start it on a stand-in webOS and ask it things (test/). On Linux and
#                            on a Mac with OpenSSL 3's headers and Node 22, else in Docker (a few minutes)
#   tools/test.sh native     the launcher's own tests (native/test/: its requests, pictures and media sources), as they are
#                            and under ASan and UBSan, then each language's texts measured where they're drawn; on
#                            Linux with the preview packages, else in Docker (under a minute)
#   tools/test.sh screens    renders every launcher screen and checks them; they land in build/screens/
#                            (on Linux with the preview packages, else in Docker; about 6 minutes). Not in
#                            CI: run it when a change touches what the launcher draws. With
#                            HOMEPLUS_PREVIEW_LANGUAGE=qps, in the test language (tools/locales.mjs pseudo)
#   tools/test.sh qml        loads the Control Center's QML (native/qml) and drives it, as LG's
#                            compositor would (on Linux with the preview packages, else in Docker)
#   tools/test.sh package    builds the .ipk for the TV and checks it (WEBOS_SDK, else Docker)
#   tools/test.sh bus        runs the service of the .ipk in dist/, the TV's own 32-bit program, on webOS's own bus, both
#                            emulated (Docker; seconds, once its image is there). Not in CI: run it before a release,
#                            and when a change touches how the service starts, luna_ls2.c or how it's built
#   tools/test.sh all        all six
# On Windows, run it in WSL.
set -eu
cd "$(dirname "$0")/.."

service() {
  echo "== the service's tests"
  jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)
  run="make -s -C service -j$jobs all test && make -s -C service -j$jobs sanitize && node --test test/*.test.js"
  if command -v node >/dev/null && { pkg-config --exists 'openssl >= 3' 2>/dev/null || [ -d /opt/homebrew/opt/openssl@3 ] || [ -d /usr/local/opt/openssl@3 ]; }; then
    sh -c "$run"
  elif command -v docker >/dev/null; then
    docker build -q -t homeplus-preview tools/native-preview >/dev/null
    docker run --rm --user "$(id -u):$(id -g)" -v "$PWD":/src homeplus-preview sh -c "$run"
  else
    echo "needs Docker, or a C compiler, Node 22 and OpenSSL 3's and zlib's headers (libssl-dev zlib1g-dev pkg-config)" >&2
    exit 1
  fi
}

native() {
  echo "== the launcher's own tests"
  run='make -s -C native test sanitize && node tools/locales.mjs check --width native/build/host/text-width'
  if [ "$(uname)" = Linux ] && [ -f /usr/include/SDL2/SDL.h ] && python3 -c 'import PIL' 2>/dev/null; then
    sh -c "$run"
  elif command -v docker >/dev/null; then
    docker build -q -t homeplus-preview tools/native-preview >/dev/null
    docker run --rm --user "$(id -u):$(id -g)" -v "$PWD":/src homeplus-preview sh -c "$run"
  else
    echo "needs Docker, or Linux with: libsdl2-dev python3-pil" >&2
    exit 1
  fi
}

screens() {
  echo "== launcher screens"
  rm -rf build/screens
  mkdir -p build/screens
  run='tools/native-preview/run.sh && python3 tools/native-preview/check-screens.py build/screens'
  if [ "$(uname)" = Linux ] && command -v xvfb-run >/dev/null && python3 -c 'import PIL' 2>/dev/null; then
    HOMEPLUS_PREVIEW_OUT=build/screens sh -c "$run"
  elif command -v docker >/dev/null; then
    docker build -q -t homeplus-preview tools/native-preview >/dev/null
    docker run --rm --user "$(id -u):$(id -g)" -v "$PWD":/src -e HOMEPLUS_PREVIEW_OUT=build/screens -e HOMEPLUS_PREVIEW_LANGUAGE homeplus-preview sh -c "$run"
  else
    echo "needs Docker, or Linux with: libsdl2-dev libssl-dev zlib1g-dev xvfb xauth libgles2 libegl1 libgl1-mesa-dri python3-pil nodejs" >&2
    exit 1
  fi
  echo "   the screens: build/screens/"
}

qml() {
  echo "== the Control Center's QML"
  if command -v qmlscene >/dev/null && command -v xvfb-run >/dev/null; then
    tools/qml-check/run.sh
  elif command -v docker >/dev/null; then
    docker build -q -t homeplus-preview tools/native-preview >/dev/null
    docker run --rm --user "$(id -u):$(id -g)" -v "$PWD":/src homeplus-preview tools/qml-check/run.sh
  else
    echo "needs qmlscene and xvfb-run, or Docker" >&2
    exit 1
  fi
}

package() {
  echo "== package"
  if [ -n "${WEBOS_SDK:-}" ]; then tools/build-release.sh; else tools/docker-build.sh; fi
  node tools/check-package.mjs
}

bus() {
  echo "== the service on webOS's bus"
  docker build -q -t homeplus-build docker >/dev/null
  docker build -q -t homeplus-bus tools/bus-check >/dev/null
  docker run --rm --cap-add SYS_PTRACE -v "$PWD":/src:ro homeplus-bus
}

case ${1:-service} in # (not "a && b": sh ignores set -e inside functions run that way)
  service | native | screens | qml | package | bus) "${1:-service}" ;;
  all) service; native; screens; qml; package; bus ;;
  *) sed -n '2,20p' "$0" >&2; exit 2 ;;
esac
