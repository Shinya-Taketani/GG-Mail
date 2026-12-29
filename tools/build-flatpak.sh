#!/usr/bin/env bash
# ユーザー単位のローカル検証用。配布サイトへの公開や管理者権限の取得はしません。
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
root="$(pwd -P)"
app_id="org.example.KubuntuMailFiles"
prepare_input() {
    python3 - "$root" "$1" <<'PY'
import os
from pathlib import Path
import stat
import sys

root, destination = map(Path, sys.argv[1:])
files = (
    "CMakeLists.txt", "data/org.example.KubuntuMailFiles.desktop",
    "src/generation_store.hpp", "src/generation_store.cpp", "src/adapters/catalog.hpp", "src/adapters/catalog.cpp",
    "src/generation_migration.hpp", "src/generation_migration.cpp", "src/generation_ui.hpp", "src/generation_ui.cpp",
    "src/main.cpp", "src/mainwindow.ui", "src/types.hpp", "src/native.hpp",
    "src/draft.hpp", "src/store.hpp", "src/filters.hpp", "src/engine.cpp",
    "src/import.cpp", "src/filestore.hpp", "src/filestore.cpp",
    "src/migration.hpp", "src/migration.cpp", "src/filterui.hpp", "src/filterui.cpp",
    "src/editor.hpp", "src/editor.cpp", "src/domain/account_registry.hpp",
    "src/application/storage_locator.hpp", "src/application/runtime_sources.hpp", "src/adapters/account_registry.cpp",
    "src/adapters/registry_io.hpp", "src/adapters/registry_io.cpp",
    "i18n/mail_en.ts", "i18n/mail_zh_CN.ts",
)
flags = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC

def directory(path):
    if not path.is_absolute() or any(p in (".", "..") for p in path.parts):
        raise ValueError("absolute directory required")
    fd = os.open("/", flags)
    try:
        for part in path.parts[1:]:
            next_fd = os.open(part, flags, dir_fd=fd)
            os.close(fd)
            fd = next_fd
        return fd
    except BaseException:
        os.close(fd)
        raise

source = directory(root)
parent = directory(destination.parent)
try:
    # mkdir is exclusive, including when the destination is a dangling symlink.
    os.mkdir(destination.name, 0o700, dir_fd=parent)
    target = os.open(destination.name, flags, dir_fd=parent)
    try:
        for relative in files:
            parts = Path(relative).parts
            src, dst = os.dup(source), os.dup(target)
            try:
                for part in parts[:-1]:
                    next_src = os.open(part, flags, dir_fd=src)
                    try:
                        os.mkdir(part, 0o700, dir_fd=dst)
                    except FileExistsError:
                        pass
                    next_dst = os.open(part, flags, dir_fd=dst)
                    os.close(src)
                    os.close(dst)
                    src, dst = next_src, next_dst
                input_fd = os.open(parts[-1], os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=src)
                try:
                    info = os.fstat(input_fd)
                    if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
                        raise ValueError("regular unlinked input required")
                    output_fd = os.open(parts[-1], os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600, dir_fd=dst)
                    with os.fdopen(output_fd, "wb") as output:
                        while chunk := os.read(input_fd, 65536):
                            output.write(chunk)
                finally:
                    os.close(input_fd)
            finally:
                os.close(src)
                os.close(dst)
    finally:
        os.close(target)
finally:
    os.close(source)
    os.close(parent)
print(f"入力準備完了: {len(files)} files")
PY
}
if [[ $# -eq 2 && "$1" == --prepare-input ]]; then
    prepare_input "$2"
    exit 0
elif [[ $# -ne 0 ]]; then
    echo '使用方法: build-flatpak.sh [--prepare-input /absolute/new-directory]' >&2
    exit 2
fi
for tool in python3 flatpak flatpak-builder awk sort sed mktemp; do
    command -v "$tool" >/dev/null || { echo "$tool が見つかりません。" >&2; exit 1; }
done
arch="$(flatpak --default-arch)"
versions="$(flatpak remote-ls --user --runtime --arch="$arch" --columns=application,branch flathub |
    awk '$2 ~ /^6\.[0-9]+$/ {
        if ($1 == "org.kde.Platform") platform[$2]=1
        if ($1 == "org.kde.Sdk") sdk[$2]=1
    } END { for (v in platform) if (v in sdk) print v }' | sort -V)"
if [[ -z "$versions" ]]; then
    echo "Flathub で $arch 用の Qt 6 Platform と SDK の共通ブランチを確認できません。" >&2
    exit 2
fi
branch="${KDE_BRANCH:-$(tail -n 1 <<<"$versions")}"
if ! [[ "$branch" =~ ^6\.[0-9]+$ ]] || ! grep -Fxq -- "$branch" <<<"$versions"; then
    printf '指定ブランチがありません。使用できる候補は以下です。\n%s\n' "$versions" >&2
    exit 3
fi
printf '選択した環境  org.kde.Platform / org.kde.Sdk   %s   %s\n' "$branch" "$arch"
mkdir -p "$root/build/flatpak"
stage="$(mktemp -d "$root/build/flatpak/input-work.XXXXXXXX")"
prepare_input "$stage/input"
cd "$stage"
manifest="$app_id.yml"
sed "s/@KDE_BRANCH@/$branch/g" "$root/tools/flatpak.yml.in" > "$manifest"
# 新規作成した空のディレクトリだけを使用します。
target="$(mktemp -d ./app-build.XXXXXXXX)"
flatpak-builder --user --install-deps-from=flathub --install --repo=repo "$target" "$manifest"
flatpak run --user --env=QT_QPA_PLATFORM=offscreen "$app_id" --self-test
printf '次のコマンドで画面を開けます。\nflatpak run --user %s\n' "$app_id"
