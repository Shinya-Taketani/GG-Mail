#!/usr/bin/env bash
# 診断のみ。パッケージや設定を変更しません。
set -u
rc=0
if [[ -f /etc/os-release ]]; then grep -E '^(PRETTY_NAME|VERSION_ID)=' /etc/os-release; fi
printf 'Desktop   %s\nSession   %s\n' "${XDG_CURRENT_DESKTOP:-unknown}" "${XDG_SESSION_TYPE:-unknown}"
for cmd in g++ cmake ctest ninja gdb pkg-config qmake6 python3 flatpak flatpak-builder code; do
    if command -v "$cmd" >/dev/null; then
        printf '%-17s %s\n' "$cmd" "$(command -v "$cmd")"
    else
        printf 'MISSING  %s\n' "$cmd"
        rc=1
    fi
done
if command -v qmake6 >/dev/null; then
    printf 'Qt  '; qmake6 -query QT_VERSION || rc=1
fi
if command -v pkg-config >/dev/null; then
    for pkg in Qt6Widgets Qt6Concurrent libpcre2-16 zlib; do
        printf '%s  ' "$pkg"; pkg-config --modversion "$pkg" || rc=1
    done
fi
if [[ -x /usr/lib/qt6/bin/designer ]]; then
    echo 'Designer  /usr/lib/qt6/bin/designer'
else
    echo 'Qt Designer が既定の場所にありません。dpkg -L designer-qt6 で場所を確認してください。'
    rc=1
fi
for cmd in lrelease lupdate linguist; do
    if [[ -x /usr/lib/qt6/bin/$cmd ]]; then
        printf '%s  %s\n' "$cmd" "/usr/lib/qt6/bin/$cmd"
    else
        echo "MISSING /usr/lib/qt6/bin/$cmd"
        rc=1
    fi
done
if ((rc == 0)); then printf 'ツール検出 OK。次に CMake と CTest で実際の動作を確認します。\n'; fi
exit "$rc"
