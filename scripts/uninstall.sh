#!/bin/sh
set -eu

# Close DAWs first. Preview with sh scripts/uninstall.sh --dry-run.
dry=0
case "${1:-}" in
    --dry-run) dry=1 ;;
    "") [ "$(id -u)" = 0 ] || { echo "Run with sudo or use --dry-run." >&2; exit 1; } ;;
    *) echo "Usage: $0 [--dry-run]" >&2; exit 2 ;;
esac

run() {
    if [ "$dry" = 1 ]; then printf '%s\n' "$*"; else "$@"; fi
}

echo "Stopping agent"
run /usr/bin/pkill -f 'wannengya Agent.app/Contents/MacOS/wannengya Agent' || true
run /bin/sleep 1

# POSIX shm objects are not files. Use only the installed cleanup entry point,
# as the console user, before removing the bundle. Older Agents lack this mode.
user="$(/usr/bin/stat -f %Su /dev/console 2>/dev/null || true)"
if [ -n "$user" ] && [ "$user" != root ]; then
    home="$(/usr/bin/dscl . -read "/Users/$user" NFSHomeDirectory 2>/dev/null | sed 's/^NFSHomeDirectory: //')"
    for app in "/Applications/wannengya Agent.app" "$home/Applications/wannengya Agent.app"; do
        bin="$app/Contents/MacOS/wannengya Agent"
        [ -x "$bin" ] || continue
        [ "$(/usr/bin/plutil -extract WNGCleanupSupported raw "$app/Contents/Info.plist" 2>/dev/null || true)" = true ] || continue
        run /usr/bin/sudo -u "$user" -- "$bin" --cleanup-shm
        break
    done
fi

echo "Removing HAL driver"
for name in Wannengya WannengyaIn12 WannengyaIn34 WannengyaIn56 WannengyaIn78 \
            WannengyaOut12 WannengyaOut34 WannengyaOut56 WannengyaOut78; do
    run /bin/rm -rf "/Library/Audio/Plug-Ins/HAL/$name.driver"
done

echo "Removing plug-ins and agent"
for prefix in "" /Users/*; do
    if [ -n "$prefix" ]; then
        [ -d "$prefix" ] && [ ! -L "$prefix" ] || continue
    fi
    for plugin in Capture Return; do
        run /bin/rm -rf "$prefix/Library/Audio/Plug-Ins/VST3/wannengya $plugin.vst3"
        run /bin/rm -rf "$prefix/Library/Audio/Plug-Ins/Components/wannengya $plugin.component"
    done
    run /bin/rm -rf "$prefix/Applications/wannengya Agent.app"
done

echo "Restarting core audio"
run /bin/launchctl kickstart -k system/com.apple.audio.coreaudiod \
    || run /usr/bin/killall coreaudiod || true
run /usr/sbin/pkgutil --forget com.wannengya.installer || true
echo "Done."
