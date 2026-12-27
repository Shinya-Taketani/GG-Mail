# GG-Mail 開発手順

開発ルールは [AGENTS.md](../AGENTS.md)、計画と完了条件は [ROADMAP.md](ROADMAP.md)、現行の実装範囲は [TESTING.md](TESTING.md) を参照してください。正式名称は GG-Mail です。Linux の KDE Plasma / Wayland を主対象とする、ファイル保存型メールソフトです。SQLite を含むローカル DB は導入しません。

## 1. 作業場所と安全なデータ

作業ルートは `~/src/GG-Mail` に統一します。[README.md](../README.md) の `GG-Mail-0.3.0` は以前の ZIP 展開例であり、この開発手順のディレクトリ名ではありません。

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

main で直接開発せず、`feature/番号-内容` または `fix/番号-内容` を使います。1つの目的につき1PRとし、要件ID・実装・テスト・関連文書を対応付けます。今回の `001` は作業番号で、公開 Issue 番号ではありません。

作業ツリーとステージがクリーンであることを確認した後、新規作業なら次のように同期して分岐します。既存編集がある場合はそのまま保全し、先に扱いを確認します。

```bash
git fetch origin
git switch main
git merge --ff-only origin/main
git switch -c feature/001-development-foundation
```

同名ブランチで今回の作業を再開する場合は、作り直さず `git status` と既存差分を確認して続けます。main が進んでいても古いコミットに巻き戻しません。

編集後にビルド・テストを実施し、未追跡ファイルも含めて差分を確認します。公開前には `git config --get user.name` と `git config --get user.email` でコミット用の名前・アドレスを確認します。必要なら GitHub の非公開用アドレスを使い、文書・差分にも個人情報が含まれないことを確認します。認証用トークンを含む remote URL を表示・共有しません。

今回の8ファイルを例にしたステージ・公開手順は以下です。これは利用者が検証結果を確認した後に行う操作で、今回の実装担当はステージ・コミット・push・PR公開を行いません。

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

`git diff --check` だけでは新規未追跡ファイルを検査できません。ステージ後の `git diff --cached --check` で8ファイルすべてを確認します。エージェントの検証では別の一時インデックスを使い、通常のステージ領域を変更しません。`git add .` や `git add --renormalize` は使いません。

GitHub で base を main にしたPRを作り、目的、関連 Issue・要件ID、確認手順、期待結果・実測結果、未実施項目、データへの影響、戻し方を記載します。レビューでは互換性、原本保護、移行・試行の無変更、保存・復旧、通信と権限、重複送信・二重振り分け防止、実データ混入、3言語、テスト、文書を確認します。未検証を合格にせず、該当なしの場合も理由を書きます。

この初回PRではテンプレートがまだ main にないため、[pull_request_template.md](../.github/pull_request_template.md) を手動で本文へコピーします。レビューとCI成功を確認してマージした後、ローカルの作業がクリーンな状態で次のように同期します。作業ブランチの削除は必要に応じて別途判断します。

```bash
git fetch origin
git switch main
git merge --ff-only origin/main
```

## 4. 標準ビルドと自動テスト

リポジトリ直下で各コマンドの成功を確認し、失敗したらその段階で調査します。

```bash
cd "$HOME/src/GG-Mail"
cmake --preset debug
cmake --build --preset debug
results_dir="$(mktemp -d)"
QT_QPA_PLATFORM=offscreen LANG=C.UTF-8 LC_ALL=C.UTF-8 \
  ctest --preset debug --no-tests=error --output-on-failure \
  --output-junit "$results_dir/gg-mail-ctest.xml"
```

設定で依存関係を検出し、ビルドで英語・簡体字中国語の TS から QM を生成してアプリに組み込みます。日本語はソース言語です。`QT_QPA_PLATFORM=offscreen` により表示サーバーなしで GUI 試験を行えます。テストは一時ディレクトリ内に合成データを作ります。

既存13件は `native`、`draft`、`store`、`engine`、`rules_import`、`filestore`、`migration`、`editor`、`filterui`、`ui_ja`、`ui_en`、`ui_zh`、`import_zip` です。詳細は [TESTING.md](TESTING.md) の表を参照してください。設計の受入試験36項目とは件数の意味が異なります。テストを削除・無効化・条件緩和して成功にしません。

CI の JUnit 照合は、既存13件の名前と各 testcase の `status="run"`、`skipped`・`failure`・`error` 要素がないことを確認します。追加テストは許容し、名前の重複は拒否します。照合処理は [.github/workflows/ci.yml](../.github/workflows/ci.yml) に置きます。処理を変更するときは同じ Python 部分をローカルの JUnit に対して実行し、一時コピーから1件を除外した場合と1件に `skipped` を付けた場合も失敗になることを確認します。失敗を作るために既存テストやデータを変更しません。

## 5. VS Code とデモの手動試験

```bash
cd "$HOME/src/GG-Mail"
code .
```

[.vscode/extensions.json](../.vscode/extensions.json) の C/C++ と CMake Tools を導入します。CMake の configure-on-open はオフです。Ctrl+Shift+B は `Mail: Build`（設定の後にビルド）、タスク実行の `Mail: Test` はビルド後にCTestを実行します。F5 では **Demo (GDB)** を選びます。`MailData (GDB)` は通常データを開くため、この開発手順では選びません。F5 前のタスクも `Mail: Build` です。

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

初回PRで GitHub 上のCI成功を確認した後の保護設定候補は、main へのPR必須、`linux-debug` 成功必須、強制push・削除禁止です。個人開発なら必須承認0人を候補にします。これらは**未設定の候補**で、この作業では GitHub の設定を変更しません。

## 7. 実装と設計の区別

目標は UI・アプリケーション・ドメイン・データアクセスの4層です。Qt Model/View を活用し、画面から保存・通信の判断を切り離します。現状は `src/main.cpp` が画面と操作の接続を持ち、`src/filterui.cpp`・`src/editor.cpp` がダイアログ、`src/engine.cpp` が副作用のない判定、`src/filestore.cpp` がファイル状態管理、`src/import.cpp`・`src/migration.cpp` が変換・移行を担当する試作です。完成した4層構成とは記載しません。

日本語を標準とし、英語と簡体字中国語に対応します。UI文言は Qt 翻訳対象にし、表示言語と保存名・IDを分離します。コード・文書の文字コードは UTF-8、改行は LF です。[.gitattributes](../.gitattributes) はテキストのLFとバイナリの無変換を指定しますが、UTF-8への自動変換はしません。

認証情報は平文で保存せず、証明書エラーを無視しません。通信機能を追加するときは [ROADMAP.md](ROADMAP.md) の段階ごとに、原本保護、移行・試行による意図しない変更の防止、重複送信・二重振り分け防止を確認します。
