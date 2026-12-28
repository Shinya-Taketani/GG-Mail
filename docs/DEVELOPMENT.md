# GG-Mail 開発手順

開発ルールは [AGENTS.md](../AGENTS.md)、計画と完了条件は [ROADMAP.md](ROADMAP.md)、現行の実装範囲は [TESTING.md](TESTING.md) を参照してください。正式名称は GG-Mail です。Linux の KDE Plasma / Wayland を主対象とする、ファイル保存型メールソフトです。SQLite を含むローカル DB は導入しません。

## 1. 作業場所と安全なデータ

作業ルートは `~/src/GG-Mail` に統一します。[README.md](../README.md) のビルド例でも同じ場所を使います。

新しい環境では、先に「2. 新規 Kubuntu 環境の依存関係」を用意してから clone します。Git やビルド用ツールが導入済みなら、そのまま以下へ進めます。

通常の開発・CI は合成データだけを使います。`~/MailData`、`~/MailData.zip`、実データの `.ggmail`、実際の `filter.txt`、実メール・添付・認証情報にアクセスしません。`examples/filter.txt` は配布済みの架空データです。`TESTING.md` の実データを使う任意試験も、この標準手順には含めません。実画面や個人情報を含むログを Git・Issue・PR に載せません。外部メールサーバーへの接続は今回行いません。

### 新規 clone（作業先がまだ存在しない場合だけ）

```bash
mkdir -p "$HOME/src"
cd "$HOME/src"
git clone https://github.com/Shinya-Taketani/GG-Mail.git GG-Mail
cd "$HOME/src/GG-Mail"
```

`~/src/GG-Mail` がすでにある場合は上の clone を実行せず、次の手順を使います。

### 既存フォルダでの作業

```bash
cd "$HOME/src/GG-Mail"
git rev-parse --show-toplevel
git status --short --branch
git branch --show-current
git log -1 --oneline
```

既存フォルダ内で再度 `git init` や `git clone` を行いません。ルートが違う、競合がある、用途不明の編集がある場合は作業を止めて確認します。利用者の編集・ステージ内容を破棄しません。次の Git 手順で作業ブランチを用意してから編集します。

## 2. 新規 Kubuntu 環境の依存関係

[CMakeLists.txt](../CMakeLists.txt) と [CMakePresets.json](../CMakePresets.json) に合わせ、C++20 対応 GCC、CMake 3.21 以上、Ninja、Qt 6.4 以上（Widgets・Concurrent・LinguistTools）、Python 3.10 以上、iconv、zlib、PCRE2 の16ビット版を使います。プリセットは `/usr/bin/g++`、Debug、`build/debug`、テスト有効、ビルド並列数2です。Kubuntu の iconv は通常 glibc に含まれます。

次は開発者自身が新しい Kubuntu 環境を用意するときのコマンドです。既存環境での今回の検証では sudo や追加インストールを行いません。

```bash
sudo apt-get update
sudo apt-get install -y \
  build-essential cmake ninja-build pkg-config python3 git gdb \
  qt6-base-dev qt6-base-dev-tools qt6-tools-dev qt6-tools-dev-tools \
  qt6-l10n-tools qt6-qpa-plugins qt6-wayland qmake6 \
  libpcre2-dev zlib1g-dev fonts-noto-cjk
```

Qt の `LinguistTools` と `lrelease` は翻訳カタログの生成に必要です。`libpcre2-dev` によって `pcre2.h` と `libpcre2-16` を利用可能にします。日本語表示のため Noto CJK フォントも用意します。

VS Code は任意の開発環境です。導入済みなら後述の推奨拡張を使えます。Designer、Flatpak、flatpak-builder は標準 Debug 試験の必須条件ではありません。[tools/check.sh](../tools/check.sh) はこれらや VS Code まで調べる環境診断であり、標準試験・CI の合否判定には使いません。[tools/build-flatpak.sh](../tools/build-flatpak.sh) はユーザー領域への Flatpak の導入・更新も行う別の手動検証です。今回の CI からは実行しません。

## 3. ブランチと通常の Git 手順

main で直接開発せず、`feature/番号-内容` または `fix/番号-内容` を使います。1つの目的につき1PRとし、要件ID・実装・テスト・関連文書を対応付けます。以下の `001` は開発基盤整備の例で、公開 Issue 番号ではありません。作業003は `feature/003-account-registry` と指定された変更一覧を使います。

作業ツリーとステージがクリーンであることを確認した後、新規作業なら次のように同期して分岐します。既存編集がある場合はそのまま保全し、先に扱いを確認します。

```bash
git fetch origin
git switch main
git merge --ff-only origin/main
git switch -c feature/001-development-foundation
```

同名ブランチで今回の作業を再開する場合は、作り直さず `git status` と既存差分を確認して続けます。main が進んでいても古いコミットに巻き戻しません。

編集後にビルド・テストを実施し、未追跡ファイルも含めて差分を確認します。公開前には `git config --get user.name` と `git config --get user.email` でコミット用の名前・アドレスを確認します。必要なら GitHub の非公開用アドレスを使い、文書・差分にも個人情報が含まれないことを確認します。認証用トークンを含む remote URL を表示・共有しません。

作業001の8ファイルを例にしたステージ・公開手順は以下です。作業003ではこの一覧を流用せず、レビューした対象を明示します。これは利用者が検証結果を確認した後に行う操作で、実装担当は依頼されたローカル作業でステージ・コミット・push・PR公開を行いません。

```bash
git status --short --untracked-files=all
git diff --check
git diff
git add -- AGENTS.md .github/workflows/ci.yml \
  .github/pull_request_template.md \
  .github/ISSUE_TEMPLATE/bug_report.yml \
  .github/ISSUE_TEMPLATE/feature_request.yml \
  .gitattributes docs/DEVELOPMENT.md docs/ROADMAP.md
git diff --cached --check
git diff --cached --stat
git diff --cached
git commit -m "開発基盤とCI・開発文書を整備"
git push -u origin feature/001-development-foundation
```

`git diff --check` だけでは新規未追跡ファイルを検査できません。上記の作業001ではステージ後の `git diff --cached --check` で8ファイルすべてを確認します。作業003ではステージが禁止されているため、未追跡ファイルを明示してUTF-8・LF・末尾空白を検査し、`/dev/null` との比較をレビュー用差分に含めます。通常のインデックスも変更しません。`git add .` や `git add --renormalize` は使いません。

GitHub で base を main にしたPRを作り、目的、関連 Issue・要件ID、確認手順、期待結果・実測結果、未実施項目、データへの影響、戻し方を記載します。レビューでは互換性、原本保護、移行・試行の無変更、保存・復旧、通信と権限、重複送信・二重振り分け防止、実データ混入、3言語、テスト、文書を確認します。未検証を合格にせず、該当なしの場合も理由を書きます。

PR本文案は [pull_request_template.md](../.github/pull_request_template.md) に沿って用意します。レビューとCI成功を確認して利用者がマージした後、ローカルの作業がクリーンな状態で次のように同期します。作業ブランチの削除は必要に応じて別途判断します。

```bash
git fetch origin
git switch main
git merge --ff-only origin/main
```

## 4. 標準ビルドと自動テスト

リポジトリ直下で各コマンドの成功を確認し、失敗したらその段階で調査します。HOME・XDGとセッションバスを隔離し、合成データの権限も `umask 077` に揃えます。Git操作はこのサブシェルの外で行います。

```bash
cd "$HOME/src/GG-Mail"
(
  set -eu
  umask 077
  gg_work="$(mktemp -d)"
  export HOME="$gg_work/home" XDG_CONFIG_HOME="$gg_work/config" XDG_DATA_HOME="$gg_work/data"
  export XDG_CACHE_HOME="$gg_work/cache" XDG_STATE_HOME="$gg_work/state" XDG_RUNTIME_DIR="$gg_work/run"
  export TMPDIR="$gg_work/tmp"
  mkdir -p "$HOME" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$XDG_CACHE_HOME" "$XDG_STATE_HOME" "$XDG_RUNTIME_DIR" "$TMPDIR"
  export DBUS_SESSION_BUS_ADDRESS="unix:path=$gg_work/no-session-bus"
  export QT_QPA_PLATFORM=offscreen LANG=C.UTF-8 LC_ALL=C.UTF-8
  cmake --preset debug
  cmake --build --preset debug
  ctest --preset debug --no-tests=error --output-on-failure --output-junit "$gg_work/gg-mail-ctest.xml"
  printf 'JUnit %s\n' "$gg_work/gg-mail-ctest.xml"
)
```

設定で依存関係を検出し、ビルドで英語・簡体字中国語の TS から QM を生成してアプリに組み込みます。日本語はソース言語です。`QT_QPA_PLATFORM=offscreen` により表示サーバーなしで GUI 試験を行えます。テストは一時ディレクトリ内に合成データを作ります。

既存13件は `native`、`draft`、`store`、`engine`、`rules_import`、`filestore`、`migration`、`editor`、`filterui`、`ui_ja`、`ui_en`、`ui_zh`、`import_zip` です。作業003で `account_store` を加え、必須は14件です。詳細は [TESTING.md](TESTING.md) を参照してください。設計の受入試験36項目とは件数の意味が異なります。テストを削除・無効化・条件緩和して成功にしません。

CI の JUnit 照合は、必須14件の名前と各 testcase の `status="run"`、`skipped`・`failure`・`error` 要素がないことを確認します。追加テストは許容し、名前の重複は拒否します。照合処理は [.github/workflows/ci.yml](../.github/workflows/ci.yml) に置きます。処理を変更するときは同じ Python 部分をローカルの JUnit に対して実行し、一時コピーから1件を除外した場合と1件に `skipped` を付けた場合も失敗になることを確認します。失敗を作るために既存テストやデータを変更しません。CIのCTestも一時HOME・XDG・無効なセッションバス・umask 077で実行します。

## 5. VS Code とデモの手動試験

```bash
cd "$HOME/src/GG-Mail"
code .
```

[.vscode/extensions.json](../.vscode/extensions.json) の C/C++ と CMake Tools を導入します。CMake の configure-on-open はオフです。Ctrl+Shift+B は `Mail: Build`（設定の後にビルド）、既存の `Mail: Test` はビルド後にCTestを実行します。作業003の正式な隔離検証には第4節のサブシェルを使います。F5 では **Demo (GDB)** を選びます。`MailData (GDB)` は通常データを開くため、この開発手順では選びません。F5 前のタスクも `Mail: Build` です。

KDE / Wayland 上の端末から直接起動する場合は、offscreen を設定せず実行します。

```bash
./build/debug/mail-files --demo --lang ja
```

以下は合成データだけを使う手動試験です。自動テストの合格とは分けて結果を記録します。メニュー末尾の「…」は省略して表記しています。

| 手順 | 期待結果 |
|---|---|
| 1. 左の「ローカル」→「受信」を選ぶ | 架空の請求書1通が見える。`受信/Billing` は空。起動時の選択は草稿なので受信を明示的に選ぶ |
| 2. 「振り分け」→「秀丸メールから移行（ZIP・filter.txt）」で `~/src/GG-Mail/examples/filter.txt` を選ぶ | 単体の架空設定を対象に移行画面が開く |
| 3. 移行先 `Local` を指定し、文字コードは自動検出で「解析して確認」を押す | 変換可2件、対応待ち0件、未対応0件。条件・順序・移動先を確認できる |
| 4. 「メールで試行」を押す | 対象1通、一致1通、保留0通、変更予定1通。移動先は `受信/Billing`。閉じても受信の1通は移動しない |
| 5. 試行を閉じ、「設定を取り込む」を押して保存を承認する | 設定のみが保存され、自動実行はオフ。受信の1通は残る |
| 6. 受信の請求書1通を選び「選択メールを振り分け」を開く | 変更予定1通、移動先 `受信/Billing` を確認できる。この時点ではまだ移動しない |
| 7. 「変更を適用（1 通）」を押して確認に同意し、適用結果を閉じる。「受信」が空になったことを確認して、左の「受信」を展開し「Billing」を選択する | 適用1通、未処理0通。「受信」直下は0通。`受信/Billing` に請求書が1通あり、本文を読める |
| 8. 「直前の振り分けを取り消す」を選んで確認に同意する。「Billing」が空になったことを確認して、左の「受信」を選択する | `受信/Billing` は0通。「受信」直下に元の請求書1通が戻り、保存済みのルールは残る |
| 9. アプリを終了する | デモの一時データは破棄される。実データは不要 |

ここでの「移動」はローカル表示状態への適用で、共有する原本の本文・添付ファイルを物理的に移動しません。「過去のルールを復元」は設定用で、メールの振り分け取消とは別です。自動実行を試す場合もデモ内に限定します。

英語・簡体字中国語は `./build/debug/mail-files --demo --lang en` と `./build/debug/mail-files --demo --lang zh` で確認します。3言語の起動・一覧・草稿の回帰は標準の `ui_ja`・`ui_en`・`ui_zh` で確認しますが、KDE の実表示、画面倍率、ネイティブダイアログ、右ドラッグは手動試験です。

## 6. CI と失敗時の調査

[GG-Mail CI](../.github/workflows/ci.yml) は main 宛ての `pull_request` と main への `push` で実行します。文書変更も対象です。作業ブランチへの push 単独では実行せず、同じ PR 更新の二重起動を避けます。更新中の同じ PR の古い実行は concurrency で取り消します。`pull_request_target` は使いません。

GitHub ホストの `ubuntu-26.04`（x64）、ジョブ表示名 `linux-debug`、15分の制限、`contents: read` のみで実行します。checkout は公式 Action の指定 SHA に固定し、資格情報を残しません。依存導入の sudo はCIランナー上だけで使い、リポジトリ秘密情報・書き込み権限・セルフホストランナー・成果物公開・自動デプロイは使いません。

設定、ビルド、CTest、JUnit照合は別ステップです。失敗したステップを開き、設定失敗なら依存関係とバージョン、ビルド失敗ならコンパイラや翻訳生成のエラー、テスト失敗なら失敗名と出力、照合失敗なら欠落・スキップ・重複を確認します。同じ標準コマンドでローカル再現します。CTest の終了コードを隠さず、`continue-on-error` は使いません。JUnit と生ログは外部へアップロードしません。

現在の対象は Debug と標準試験です。翻訳の全件監査、静的解析、サニタイザー、実 Flatpak ランタイム試験は [ROADMAP.md](ROADMAP.md) の後続候補です。

main の推奨設定はPR必須、GitHub Actions の `linux-debug` 成功必須、強制push・削除禁止です。個人開発時は必須承認を0人とします。[リポジトリのルール](https://github.com/Shinya-Taketani/GG-Mail/rules)で現在の適用状況を確認してください。

## 7. 実装と設計の区別

目標は UI・アプリケーション・ドメイン・データアクセスの4層です。Qt Model/View を活用し、画面から保存・通信の判断を切り離します。現状は `src/main.cpp` が画面と操作の接続を持ち、`src/filterui.cpp`・`src/editor.cpp` がダイアログ、`src/engine.cpp` が副作用のない判定、`src/filestore.cpp` がファイル状態管理、`src/import.cpp`・`src/migration.cpp` が変換・移行を担当する試作です。完成した4層構成とは記載しません。

日本語を標準とし、英語と簡体字中国語に対応します。UI文言は Qt 翻訳対象にし、表示言語と保存名・IDを分離します。コード・文書の文字コードは UTF-8、改行は LF です。[.gitattributes](../.gitattributes) はテキストのLFとバイナリの無変換を指定しますが、UTF-8への自動変換はしません。

認証情報は平文で保存せず、証明書エラーを無視しません。通信機能を追加するときは [ROADMAP.md](ROADMAP.md) の段階ごとに、原本保護、移行・試行による意図しない変更の防止、重複送信・二重振り分け防止を確認します。

## 8. 作業003の保存先台帳

[StorageLocator](../src/application/storage_locator.hpp) は一覧・解決・明示登録を画面から分離します。[ドメイン型](../src/domain/account_registry.hpp) と [保存アダプター](../src/adapters/account_registry.cpp)、[厳格JSONと同期保存](../src/adapters/registry_io.cpp) を追加しました。既存コードを一括移動せず、メイン画面と設定移行先の列挙、`gg::Account` の解決に接続しています。アカウント追加画面・通信設定はまだありません。

メールルートをM、`M/.ggmail/profiles/default` をD、設定ルートをXとします。Xは絶対パスの `XDG_CONFIG_HOME/gg-mail`、未設定・空・相対なら `~/.config/gg-mail` です。デモ・自己試験では一時ルートと専用Xを使い、初期草稿の作成前に [RuntimeSources](../src/application/runtime_sources.hpp) を組み立てます。旧草稿・ルール・台帳・一時ファイルのID発行と草稿・ルール保存・デモ新着の時刻を差し替え、既存ワーカースレッドでも同じ依存先を使います。旧草稿のID表記は従来の大文字16進32桁を維持します。通常呼出しの既定は従来の実時刻・乱数です。台帳自体に時刻は保存しません。保管庫アダプターやネットワーク処理は作業003にはありません。

- 空の正当なルートは従来どおり管理印・Local・標準5フォルダを初期化します。無印の非空データは参照専用です。一覧・試行・取消だけで台帳・設定・ロックは作りません。一覧で本文・添付は読みません。
- `list()` の未登録候補tokenは起動中の同名・同実体で安定します。観測した改名・消失・同名別実体では旧tokenを失効させ、新tokenを提示します。旧tokenの名前を黙って更新しません。登録済みlegacyの改名は隔離対象のままです。`newMailbox()` はメモリ上の候補だけを作ります。
- `registerMailbox` が明示登録を行います。初回はtoken/manifestRev、中断復旧は後述の確認参照を渡します。Dのロックを先に取り、ロック後と確定前に期待版・内容・実体を再確認します。P・AはUUID v4で、再登録しても変えません。
- 旧保存先の物理名を変えず、旧名の元のUTF-8バイト列から求めたKを維持します。既存の `D/accounts/K` と旧owner、メールID・相対パス、ルール・状態・取消履歴はそのままです。既存草稿の書換・一括移行はしません。
- 新設保存先は `legacyName=null`、`D/accounts/A`、owner=Aで、5フォルダを論理生成します。新規草稿用の解決先は登録済みlegacyもmanagedも `D/accounts/A/drafts` です。legacyのbaseはK、ownerは元名を維持し、A未発行時のdraftsは未確定の空パスです。旧APIの草稿保存先は従来どおりで、旧草稿の保存方式・併読・振り分け対象の切替は作業008に残します。未確定パスへの書込や一覧だけでのフォルダ作成は行いません。
- 初回はXの同一親に専用の0700一時ディレクトリを排他作成し、その中でinstallation.jsonを同期してから、Xの名前へ置換禁止でrenameし親を同期します。作成時の親・一時領域のFDと発行したIを保持し、公開直前、公開後、設定ロック後、後続ファイルの確定前に実体とIの内容を照合します。公開後の確認不能は結果未確認として停止します。manifest確定後に `X/profiles/P/accounts.json` の空形式を同期し、bindingを最後の設定ファイルとして確定します。既存accounts.jsonを空で上書きしません。通信登録Cはまだ作りません。
- X公開前の中断は、未公開の一時領域を既存設定と混同せず、新しい明示登録で再試行できます。公開後は既存Iを再利用します。未公開の一時領域が残っても自動採用・削除はしません。既存XのI欠落は、空・write.lockだけ・台帳未作成でも再発行を拒否します。並行初期化で他者のXを上書きしません。
- 中断後は現物を本人が確認した時点で `confirmMailbox(Aまたは有効な元候補token, 現在版)` を取得し、その不透明な `MailboxConfirmation` を `registerMailbox(確認参照)` に渡します。root・X・I/P/A・台帳版/内容・元名・対象領域の存在とdevice/inodeを値として捕捉し、入口・ロック後・各確定前で照合します。確認待ちにFDやロックを持ち越しません。未完了復旧をAとtrueだけでは許可しません。再起動後は改めて現物を確認します。list/resolveやロック後の取得値で期待値を更新しません。再確認だけで既存bindingの不一致を付け替えることはできません。I欠落、複製P、ルート・旧フォルダの差し替え、不正台帳は書込を止め、自動補修・I再発行・別ルートへの再結合をしません。

managed保存先はAごとの完了記録 `X/profiles/P/managed-<A>.json` とbase/draftsの実体一致を必要とします。独立した厳格JSONのキーはformat=1、installationId、profileId、accountId、root、base、draftsだけです。root/base/draftsはdevice/inodeです。既存format 1のmanifest/accounts/bindingにはキーを追加しません。manifest→初回空accounts→bindingの順序を維持し、base/draftsを排他生成、drafts・base・accounts親を同期し、元FDと名前を再照合してから完了記録を同期確定します。以前のbindingや領域の存在だけでは追加完了になりません。記録なし・途中停止は参照専用とし、対象Aの現物の明示確認でだけ再開します。未完了のAを飛び越えた追加は拒否します。不正・不一致の完了記録を自動上書きせず、根拠のない旧領域を一括採用・削除しません。

作業003のレビュー修正では、候補tokenと確定したAの対応を起動中に保持します。同じ候補を最新の版で再送してもA・行・revision・保存領域を増やさず、古い版は競合として拒否します。manifest確定後の失敗でも同じAを再利用し、再起動後は既存Aの明示再確認で復旧します。

一覧の異常はプロファイル全体と個別の保存先を分けます。root・P・I・共有台帳の不整合は全体の書込を止め、単一候補の危険な権限や単一legacyの実体交換は該当先だけを再確認待ちにします。bindingの全実体を候補全件と照合し、同じM内で別名に移された元の実体と同名の交換先も保護します。別名から新しいK・Aを割り当てて再登録しません。正常先の閲覧・ローカル操作は維持しますが、個別異常を理由に共有bindingを再生成しません。

通常一覧と移行先一覧は、FDを持たない `AccountReference` に候補token／P・Aとroot・旧保存先・管理領域・草稿先のdevice/inodeを保持します。開く対象だけをFD付きAccountに変換し、一覧の期待値と再照合します。編集・移行・ワーカーはそのAccountを所有して寿命を保ち、Dロック取得後と書込・rename直前にも再検査します。作成済み草稿先のFDも固定し、実保存に使用します。legacyの草稿先が未作成なら確認済みの親で排他作成・置換禁止の公開を行い、競合で作られた草稿先を採用しません。managedの未完成領域は通常保存では補修しません。

画面は初回表示・選択中・再選択待ちを区別します。選択時の参照値を保存し、失効したAccountからの参照取得が1回目の再読込を妨げないようにします。対象変更後は1回のF5・ボタンで一覧を更新し、変更操作を止めたまま本人のマウス/キー選択と対象照合を待ちます。資源不足や共有台帳の異常を単なる失効として無視しません。

草稿は検証・シリアライズ・添付読込を1回、管理領域作成より前に行います。作成後の例外・取消では、その操作が作成して同一性を照合したbase/draftsだけを記録から一覧参照へ反映します。外部が作った別実体を採用しません。草稿画面の状態制御は共通化し、入力5項目をメモリに保持します。EML未作成が確実な準備同期失敗は「保存先を再確認」で元の親/子FD・参照を再検証し再同期します。再確認だけでは保存せず、本人の保存を待ちます。失敗継続・交換では復旧しません。確定の可能性がある場合は再保存と保存先変更を止め、差出人・宛先・件名・本文を選択/コピー可能な読取専用、添付変更を無効にします。キーだけでなく入力メソッドの確定・ドロップも止めます。元の保存記録の対象、生成名、実体、サイズ、内容ハッシュで結果を照合し、確認不能なら入力を保持します。記録が空・確定後のファイル欠落だけで未保存と断定しません。入力の自動退避は行いません。

EMFILE・ENFILEによるFD不足は一時的な資源不足として通知し、危険な権限や実体不整合の異常登録と区別します。FDのソフト上限を下げる試験は独立した合成試験子プロセスだけで実行し、親・システム・ハード上限は変更しません。

管理ファイルは厳密なUTF-8・JSON・format=1、4 MiB以下、台帳1,024件以下とし、未知キー・型違い・必須欠落・全階層のデコード後重複キーを拒否します。ディレクトリFDを固定し、成分ごとのO_NOFOLLOW、所有者・権限・種別・実体・ハードリンクを検査します。新設は0700/0600で、既存メールの一括chmodはしません。stickyな一時領域の親は許容しますが、選択した子の所有・権限と実体を検査します。

EML・新規JSONはO_TMPFILEの匿名FDへ完全書込・ファイル同期後、元FDからlinkatで上書き禁止の確定を行います。保存記録なしでも同じ保護を使い、確定後・親同期前後に実体とバイト列を照合します。既存JSONは旧値/CASと排他を維持し、主なcheckpointを終えてから隠しsource名を公開し、元の宛先を再照合してrenameします。確定syscallのEIOや確定後不一致/同期失敗は結果不明で停止します。特権は要求せず、AT_EMPTY_PATHが許可されない環境では/proc/self/fd経由で同じFDをリンクします。O_TMPFILEや必要なFDリンクが使えない場合は保護の弱い方式へ切り替えません。実Flatpak内での利用可否は未検証です。

**保証の限界**：既存JSONのsource link公開後にも元の宛先を照合しますが、最終照合の完了からrenameのカーネル呼出しまでに、同じUIDの別処理がロックを無視して確定元・宛先を交換する競合は解決していません。事前statと直後検査による完全防止は主張しません。最終検査後の同じUIDによる内容の直接変更も防止できません。所有が不確かな名前をunlink/巻戻ししないため、失敗後に隠しsource link、孤立したルール世代、legacy草稿用の準備領域が残る場合があります。自動削除せず、操作を止めて元領域と設定を保全し、別途所有と内容を確認して扱います。試験用一時領域の後始末警告も、試験を弱めて隠しません。第4回レビューのF3の判定と復旧上の制限は次節を参照してください。

Flatpak入力だけの検証は、存在しない新規入力先を指定します。これはFlatpakコマンド・ネットワーク・インストールを呼びません。フル実行は利用者環境への導入を含むため、この作業では実行しません。

```bash
gg_work="$(mktemp -d)"
bash tools/build-flatpak.sh --prepare-input "$gg_work/input"
cmake -S "$gg_work/input" -B "$gg_work/build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$gg_work/build" --parallel 2
```

完了記録のない旧managed領域は一括信頼せず、現在の実体の明示確認で対象Aだけを復旧します。旧版は新しい完了記録を解釈しないため、旧版へ戻しても今回の保護が維持されるとは扱いません。コードを戻す際も台帳・完了記録・草稿・設定を削除したり移行元へ書き戻したりせず、まずメールルートと設定を保全します。作業004は、今回のレビュー・PR・CI成功・main統合後の別依頼で開始します。

## 9. 作業003・第4回レビューの保存と復旧

2026年12月28日の第4回修正はF1～F7を対象とし、アプリの版は0.3.1を維持します。**F3は部分修正で、マージ保留です。** 標準試験の成功をF3の解消に置き換えません。以下は作業003で確認する範囲であり、A01・A02・A09・S08、v0.4.0全体、通信機能や正式版の受入完了を宣言するものではありません。過去の検証と今回の実測は [TESTING.md](TESTING.md) で分けて記録します。

| 指摘 | 実装の判断と検証する経路 |
|---|---|
| F1 別更新の保全 | `filestore.cpp` の読取結果と同時に不存在、またはdev/inode・mode/uid/nlink・サイズ・mtime/ctime・元バイト列を保持し、保存判断の証拠として `publish` に渡す。state適用・取消、folders作成、現行ルール切替で当初の証拠を使い続ける。新規/既存のstateとfolders、同内容別実体・同一実体の内容変更、undoとcurrent切替の競合を試験する |
| F2 未確認baseへの書込み | 選択時のbaseIdentityが空なら全書込入口で排他作成する。既存実体を期待した場合は作成せず照合し、消失・再作成・交換を拒否する。草稿・ルール・フォルダ・状態適用と共通の取消・履歴復元・移行経路を保護する。未作成Kの取消試験は履歴の前提条件での停止と区別する |
| F3 最終切替境界 | 元の読取証拠をsource link公開後にも照合する暫定対策を行う。テスト専用のrename差替えで最終照合後の確定元交換と宛先交換を別々に直接試験する。既存EML・sample.json・folders.jsonと追加state.jsonの段階別試験を、この境界試験の代わりにしない |
| F4 取消後も続く同期失敗 | 書込み時に確認済みMからbaseまでの管理階層の親子を再照合・同期し、草稿ではlegacyの草稿親子またはmanagedのbase/draftsも再同期する。receiptや元ダイアログを破棄した後とAccount再生成後にも継続EIOを検出する |
| F5 旧managedの個別復旧 | 正常な共有bindingを確認した既存プロファイルでは、不足する完了記録のうち本人が確認したAだけを同期・排他確定する。別Aの不足記録や未確認legacyを一括承認せず、正常なbindingと他の完了記録を再作成しない |
| F6 完了記録の局所隔離 | 共有installation・台帳・bindingの検証と、Aごとの完了記録の検証を分ける。個別記録に由来する形式・権限・実体の異常だけを該当Aへ限定し、正常先で実際の閲覧・保存・読戻しを確認する。共有異常は全体保護、Resourceは一時的な資源不足として扱う |
| F7 自己作成後の選択維持 | `Account::ownedReference(before)` で今回のAccountが排他作成してpinした実体の追加だけを取得する。画面の選択・元参照・一覧の対応を照合してから再読込前に反映する。初回/2回目の実ルール保存、編集中のフォルダ作成後取消、途中失敗、外部作成・交換を日英中の実ダイアログで確認する |

### 読取証拠と自己作成の扱い

F1の比較基準は、更新内容を決めるために読み出した時点のものです。`before-write`以後や再trialで新しい内容を見つけても、保存の期待値へ取り込み直しません。読取前の名前・開いたFD・読取後のFDと名前を照合し、不存在はENOENTだけと区別します。読取失敗、不正形式、上限超過を空データとして保存しません。台帳関連の4 MiB上限と、振り分け関連ファイルの128 MiB上限を維持します。

`createFolder`は検査と更新に同じ読取結果を使います。`apply`は再評価前のstate証拠を保持し、処理済みevent、コピー、取消履歴を別更新で失わせません。ルール世代の本体は新規限定で保存し、`rules/current.json`の切替には元の世代・実体・旧内容を照合します。新世代の確定前検査を先に済ませ、不要な公開ディレクトリを先行作成して後から名前だけで削除する方式を使いません。公開後の中断で残った世代を現行として自動採用しません。

F2とF7の参照更新は、同じパスへ見えるものを新たに開いて承認する処理ではありません。元のAccountが排他作成した実体だけを作成時のFDからpinし、現在の参照を検証したうえで、元参照との差がそのidentity追加だけかを調べます。`AccountReference`のbaseIdentity比較は維持します。途中失敗や取消でも安全な実体の参照は維持できますが、この参照の返却自体は保存・同期の成功を示しません。外部作成や作成後交換では参照を採用せず、一覧を更新して本人のマウス/キーによる再選択を待ちます。

移行先が現在選択中のAccountと同じ場合も、移行画面で捕捉した参照と現在の参照が一致する場合に限りSelectionを共有します。別の移行先は捕捉済みAccountReferenceから開きます。これにより移行処理自身が初回作成したKの証拠だけを呼出元へ伝え、外部作成したKを後から結び直しません。

### 準備失敗とmanaged復旧

F4の再同期は書込経路だけで行います。確認したMより上の祖先や無関係な親を同期せず、読取・一覧を開くだけでは修復しません。作成済みの名前が存在していても、親子の実体を照合して同期が成功するまで次のEMLを確定しません。同期失敗が続く間は、元画面での再確認も、取消後に開いた別画面の保存も成功扱いにしません。障害解除後は本人が現在の入力を明示保存し、取り消した本文を後から自動保存しません。入力検証・添付読込を管理領域作成より先に行う仕様は維持します。

旧managedの完了記録欠落は、共有I・P・台帳内容・bindingが正常で、選択Aのbase/draftsの実体を明示確認できた場合だけF5の個別復旧対象になります。他にも不足Aがあることを理由に一括承認したり、無関係な未確認legacyをbindingへ取り込んだりしません。復旧済みのI・P・A、台帳の行・版、元の草稿・ルール履歴を維持します。無確認再送、未完了を飛び越える追加、古い版・失効確認参照・交換先は拒否します。

完了記録の欠落と破損は別です。未知キー・型・重複キー・ID・所有者・権限・リンク・実体の検証を緩めず、不正記録を欠落扱いして復旧・上書き・削除しません。未知キー付き記録への明示再登録はInvalidです。正常なLocalと別managedの操作は維持しますが、共有installation、manifest、accounts、binding、root自体の不整合を個別記録の異常として握りつぶしません。

### F3の残件と必要な判断

既存名の最終照合とrenameはLinux上で一つのinode条件付き置換にはできません。今回の最終境界試験では、確定元を交換すると別inodeが確定されてからUncertainになる場合と、宛先の別更新を上書きして成功する場合を直接確認しています。誤確定、renameによる他者inodeの最終名からの削除、別更新消失、誤成功を、例外後の後始末による削除とは分けて記録します。事後Uncertainだけで別更新の保全を保証したとは扱いません。EMLと新規JSONの匿名FD・置換禁止link・同期・照合は維持します。

| 方針候補 | 現行の決め方と競合 | 中断復旧・旧版との関係 |
|---|---|---|
| 現行形式を維持 | 既存の最終名が現行。共有ロック参加者は直列化できるが、非参加の同UID処理との最終check→rename競合が残る | 不明は停止し、元内容・実体を確認する。今回の暫定実装だがF3完了解除の根拠にはしない |
| 不変世代と可変currentファイル | 世代本体は残せるが、currentのcheck→renameへ同じ競合を移すだけでは解消しない | 中断世代とcurrentの整合、旧版の書込み、共存・移行方針の判断が必要 |
| 追記専用の不変操作・世代集合 | 排他的な新名確定で分岐を残し、最大IDやmtimeで一方を黙って勝者にしない意味論が必要 | 完了記録だけを採用し、分岐は本人に提示する設計、形式変更と旧版書込み制限の判断が必要 |

保証を共有ロック参加者だけへ限定する変更や、非互換形式への移行は今回独断で採用しません。同UIDの非参加処理も含む保証をどの方式で満たすか、分岐をどう扱い旧版とどう共存するかの判断と、残る条件の解消をマージ前に必要とします。

異常時は操作と競合する同UID処理を止め、メールルートと設定のコピーを保全します。元の実体・内容・世代連鎖・bindingを確認してから本人が再選択します。Uncertainでは自動再実行、名前だけの巻戻し、所有不明の一時名や孤立世代の自動削除・採用をしません。草稿の結果不明では既存の読取専用・入力保持・内容照合を維持します。renameで失われた別更新は保存先だけから必ず復元できるとは限らず、更新元の保持コピーやバックアップが必要です。旧版へ戻す操作でも完了記録を消して保護を解除しません。F3のマージ保留中は作業004へ進みません。
