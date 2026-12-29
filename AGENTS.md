# GG-Mail の開発ルール

詳細は [開発手順](docs/DEVELOPMENT.md) と [ロードマップ](docs/ROADMAP.md) を参照してください。報告と開発文書は日本語で書きます。

- 正式名称は GG-Mail。Linux、KDE Plasma / Wayland を対象とし、C++20、Qt 6 Widgets、CMake、Ninja、CTest、Flatpak を使います。メールはファイルに保存し、SQLite を含むローカル DB は導入しません。
- 日本語を標準とし、英語と簡体字中国語に対応します。UI 文言は Qt の翻訳対象にし、表示言語と保存名・ID を分離します。コード・文書は UTF-8、改行は LF です。
- 設計の目標は UI・アプリケーション・ドメイン・データアクセスの4層です。Qt Model/View を活用し、保存・通信の判断を画面から切り離します。現行の試作構成と将来の目標を区別し、今回と無関係な再構成をしません。
- main で直接開発しません。`feature/番号-内容` または `fix/番号-内容` を使い、1つの目的につき1PRにまとめます。要件ID・実装・テスト・関連文書を対応付け、実施した検証と未検証事項を分けて報告します。
- 通常の開発と CI は合成データだけを使います。`~/MailData`、`~/MailData.zip`、実データの `.ggmail`、実際の `filter.txt`、実メール・添付・認証情報にはアクセスしません。`examples/filter.txt` は配布済みの架空データです。合成データの一時領域は既存のデモ・テストに任せます。
- 実画面や個人情報を含むログを Git・Issue・PR に載せません。原本の保護、移行・試行による意図しない変更、重複送信・二重振り分けの防止をレビューします。認証情報を平文保存せず、証明書エラーを無視しません。v0.4.0 の作業では外部メールサーバーへの接続・DNS・OAuth 認可を追加しません。デモ・自己試験は設定領域とID発行を差し替え、実保管庫を照会しません。
- テストの削除・無効化・条件緩和で成功扱いにしません。アプリケーションのバージョン番号は、明示されたリリース作業時にのみ更新します。変更範囲は依頼に従い、利用者の既存編集・ステージ内容を保全します。

標準のビルド・テストはリポジトリ直下で、以下の独立したサブシェル内で順番に実行します。Git操作は一時HOMEの外で行います。

```bash
(
  set -eu
  umask 077
  gg_work="$(mktemp -d)"
  export HOME="$gg_work/home" XDG_CONFIG_HOME="$gg_work/config" XDG_DATA_HOME="$gg_work/data"
  export XDG_CACHE_HOME="$gg_work/cache" XDG_STATE_HOME="$gg_work/state" XDG_RUNTIME_DIR="$gg_work/run"
  export TMPDIR="$gg_work/tmp"
  mkdir -p "$TMPDIR" "$HOME" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$XDG_CACHE_HOME" "$XDG_STATE_HOME" "$XDG_RUNTIME_DIR"
  export DBUS_SESSION_BUS_ADDRESS="unix:path=$gg_work/no-session-bus"
  export QT_QPA_PLATFORM=offscreen LANG=C.UTF-8 LC_ALL=C.UTF-8
  cmake --preset debug
  cmake --build --preset debug
  ctest --preset debug --no-tests=error --output-on-failure --output-junit "$gg_work/gg-mail-ctest.xml"
  printf 'JUnit %s\n' "$gg_work/gg-mail-ctest.xml"
)
```

必須18件は既存の `native, draft, store, engine, rules_import, filestore, migration, editor, filterui, ui_ja, ui_en, ui_zh, import_zip` と作業003の `account_store, generation_store, generation_recovery, generation_migration, generation_ui` です。CI の JUnit 検証で名前と成功を確認します。デモは `./build/debug/mail-files --demo --lang ja` を使います。作業004以降は、前段のレビュー・CI成功・main統合後の別依頼で行います。
