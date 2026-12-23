#!/bin/sh
# The service as it ships, on webOS's own bus: the package's 32-bit ARM program, with ls-hubd and luna-send from the
# toolchain, all emulated. Every other test runs a build for this computer, on a stand-in for the bus: only this one
# runs what the TV gets, with its compiler's guards and its libraries.
# `tools/test.sh bus` runs it, as root in its own Docker image, on the package in dist/. (SYS_PTRACE: the hub looks at
# which program a caller is, in /proc.)
set -u
cd "$(dirname "$0")/../.."
APP=com.github.pbalazaar.homeplus SVC=$APP.service APPS=/media/developer/apps/usr/palm
EXE=$APPS/services/$SVC/homeplus-service LOG=/tmp/homeplus-service.log L=/usr/share/luna-service2
VERSION=$(sed -n 's/.*"version": *"\([^"]*\)".*/\1/p' native/appinfo.json)
failed=0

die() { echo "bus-check: $*" >&2; exit 1; }
want() { # what it's about, the words to look for (a pattern), what was said
  if printf '%s' "$3" | grep -qE "$2"; then echo "ok   $1"; else
    echo "FAIL $1"; echo "     wanted: $2"; echo "     got:    $(printf '%s' "$3" | head -c 600)"; failed=1; fi
}
call() { luna-send -n 1 -w 6000 "$@" 2>&1; }
eventually() { # a command, until it says yes: 10 s at most
  for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do "$@" >/dev/null 2>&1 && return 0; sleep 0.5; done
  return 1
}

# ---- the package, as webOS unpacks it
set -- dist/*.ipk
[ -f "$1" ] && [ $# = 1 ] || die "needs one package in dist/ (tools/docker-build.sh)"
mkdir -p /media/developer/apps /var/lib/webosbrew/init.d /tmp/ipk
(cd /tmp/ipk && "$WEBOS_SDK/bin/arm-webos-linux-gnueabi-ar" x "/src/$1" && tar xzf data.tar.gz -C /media/developer/apps) \
  || die "can't unpack $1"
"$EXE" --default-home-guard >/dev/null 2>&1; [ $? -lt 126 ] || die "this computer doesn't run 32-bit ARM programs: \
Docker needs QEMU's (docker run --privileged --rm tonistiigi/binfmt --install arm)"

# ---- the bus: the hub, who may do what (every program is the emulator to it, by either of its names), and what starts whom
root=$("$WEBOS_SDK/bin/arm-webos-linux-gnueabi-gcc" -print-sysroot)
"$WEBOS_SDK/bin/arm-webos-linux-gnueabi-gcc" -o /usr/local/bin/stand-in tools/bus-check/stand-in.c \
  -I"$root/usr/include/luna-service2" -I"$root/usr/include/glib-2.0" -I"$root/usr/lib/glib-2.0/include" \
  -L"$root/usr/lib" -lluna-service2 -lglib-2.0 -Wl,-rpath-link,"$root/usr/lib" || die "can't build the stand-in"
mkdir -p /var/run/ls2 $L/manifests.d $L/containers.d $L/proxy-agents.d /var/luna-service2/manifests.d \
  /var/luna-service2-dev/manifests.d
names="\"$SVC\" \"com.webos.applicationManager\" \"com.webos.lunasend-*\""
all=$(for n in $names; do printf '{"service":%s,"outbound":["*"],"inbound":["*"]},' "$n"; done)
for qemu in qemu-arm qemu-arm-static; do
  echo "{\"exeName\":\"/usr/bin/$qemu\",\"type\":\"privileged\",\"trustLevel\":\"oem\"," \
    "\"allowedNames\":[$(echo $names | tr ' ' ',')],\"permissions\":[${all%,}]}" > $L/roles.d/check.$qemu.role.json
done
all=$(for n in $names; do printf '%s:["homeplus"],' "$n"; done)
echo "{${all%,}}" > $L/client-permissions.d/check.perm.json
echo "{\"homeplus\":[\"$SVC/*\",\"com.webos.applicationManager/*\"]}" > $L/api-permissions.d/check.api.json
unit() { printf '[D-BUS Service]\nName=%s\nExec=%s\nType=dynamic\n' $SVC "$1" > $L/services.d/check.service; }
unit "/usr/bin/setpriv --reuid=5000 --regid=5000 --clear-groups $EXE"
printf '[D-BUS Service]\nName=com.webos.applicationManager\nExec=/usr/local/bin/stand-in\nType=static\n' > $L/services.d/stand-in.service
cat > $L/manifests.d/check.manifest.json <<END
{"id":"check","version":"1.0.0","roleFiles":["$L/roles.d/check.qemu-arm.role.json","$L/roles.d/check.qemu-arm-static.role.json"],
 "clientPermissionFiles":["$L/client-permissions.d/check.perm.json"],
 "apiPermissionFiles":["$L/api-permissions.d/check.api.json"],
 "serviceFiles":["$L/services.d/check.service","$L/services.d/stand-in.service"]}
END
cat > $L/manifests.d/luna-service2.manifest.json <<END
{"id":"luna-service2","version":"1.0.0","clientPermissionFiles":["$L/client-permissions.d/luna-service2.perm.json"],
 "apiPermissionFiles":["$L/api-permissions.d/luna-service2.api.json"],
 "groupsFiles":["$L/groups.d/luna-service2.groups.json"]}
END
sed -i 's/^ExecPrefix=.*/ExecPrefix=/' /etc/luna-service2/ls-hubd.conf
ls-hubd -i /var/run/ls2 -c /etc/luna-service2/ls-hubd.conf >/tmp/hub.log 2>&1 &
eventually test -s /var/run/ls2/ls-hubd.pid || { cat /tmp/hub.log; die "the hub didn't start"; }
stand-in &
apps() { call luna://com.webos.applicationManager/listApps '{}' | grep -q Netflix; }
eventually apps || die "nothing gets through on the bus: $(call luna://com.webos.applicationManager/listApps '{}')"

status() { curl -s -m 5 http://127.0.0.1:47823/api/status; }
gone() { ! pgrep -f "$EXE"; }

# ---- its first start after an install: webOS runs it without root, with root's files around from before an update
echo "from before" > $LOG; chmod 600 $LOG
want "the hub starts it when it's asked for something" "\"returnValue\":true.*\"version\":\"$VERSION\",\"uid\":5000" "$(call luna://$SVC/ping '{}')"
want "it says that it hasn't root" '"elevated":false.*"token":false' "$(status)"
curl -s -m 5 -o /dev/null -X POST -d '{}' http://127.0.0.1:47823/api/restart
eventually gone
want "and stops when the launcher has had it elevated" '^gone$' "$(pgrep -f "$EXE" || echo gone)"

# ---- elevated, as Homebrew Channel leaves it
unit "$EXE"; pkill -HUP ls-hubd
want "it starts with root" "\"uid\":0" "$(call luna://$SVC/ping '{}')"
pid=$(pgrep -f "$EXE" | head -1)
TOKEN=$(cat $APPS/applications/$APP/api-token 2>/dev/null)
want "its API answers" '"elevated":true.*"token":true' "$(status)"
want "the TV's apps come over the bus" '"title":"Netflix"' "$(curl -s -m 9 -H "X-Homeplus-Token: $TOKEN" http://127.0.0.1:47823/api/apps)"
want "luna-send may ask it for more" '"returnValue":true' "$(call luna://$SVC/stremioStatus '{}')"
want "another app may not" 'not permitted' "$(call -a com.example.other luna://$SVC/stremioStatus '{}')"
want "but anyone may see that it's there" '"returnValue":true' "$(call -a com.example.other luna://$SVC/ping '{}')"
want "a method it doesn't have is refused" 'Unknown method' "$(call luna://$SVC/nothere '{}')"
eventually grep -q 'foreground netflix -> youtube' $LOG
want "it follows what's in front" 'foreground netflix -> youtube' "$(cat $LOG)"
eventually test -L /var/lib/webosbrew/init.d/50-homeplus # (2 s after its start)
want "it links its boot script" "$APP/init.d/50-homeplus" "$(readlink /var/lib/webosbrew/init.d/50-homeplus)"

kill -SEGV "$pid"; sleep 1
eventually grep -q 'image server listening' $LOG
want "after a crash it starts again by itself" "^$pid$" "$(pgrep -f "$EXE")"
want "with the crash in the log before" 'crash' "$(cat $LOG.1)"
want "and is on the bus again" '"returnValue":true' "$(call luna://$SVC/ping '{}')"

pkill -f "$EXE"; sleep 1 # (as webOS stops it for an update)
want "it stops when webOS stops it" '^gone$' "$(pgrep -f "$EXE" || echo gone)"
want "and the hub starts it the next time" '"returnValue":true' "$(call luna://$SVC/ping '{}')"

if [ $failed != 0 ]; then echo "---- the service's log"; tail -40 $LOG; echo "---- the hub's"; tail -20 /tmp/hub.log; die "FAILED"; fi
echo "bus-check: ok"
