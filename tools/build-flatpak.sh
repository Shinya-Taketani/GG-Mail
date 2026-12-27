#!/usr/bin/env bash
# ユーザー単位のローカル検証用。配布サイトへの公開や管理者権限の取得はしません。
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
root="$(pwd -P)"
app_id="org.example.KubuntuMailFiles"
for tool in flatpak flatpak-builder awk sort sed mktemp; do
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
cd "$root/build/flatpak"
mkdir -p input/src input/i18n input/data
# プロジェクト内のビルド生成物、Git情報、メール等をコピーしないよう、必要なファイルだけを選びます。
cp "$root/CMakeLists.txt" input/
cp "$root/data/$app_id.desktop" input/data/
cp "$root"/src/*.{cpp,hpp,ui} input/src/
cp "$root"/i18n/{mail_en,mail_zh_CN}.ts input/i18n/
manifest="$app_id.yml"
sed "s/@KDE_BRANCH@/$branch/g" "$root/tools/flatpak.yml.in" > "$manifest"
# 新規作成した空のディレクトリだけを使用します。
target="$(mktemp -d ./app-build.XXXXXXXX)"
flatpak-builder --user --install-deps-from=flathub --install --repo=repo "$target" "$manifest"
flatpak run --user --env=QT_QPA_PLATFORM=offscreen "$app_id" --self-test
printf '次のコマンドで画面を開けます。\nflatpak run --user %s\n' "$app_id"
