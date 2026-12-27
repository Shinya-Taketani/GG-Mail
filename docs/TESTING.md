# GG-Mail 0.3.0　実装範囲と検証記録

2026年12月27日。基本設計書 v0.2 第17～21章の F06・F07 が対象です。ローカル試作版の結果を記します。初版の全36項目には別途、送受信や Windows 実機での照合が必要です。

## 再実行方法

プロジェクトのルートで実行します。CTest の標準試験は一時ディレクトリに合成データを作成するため、実メールは不要です。

現在の再実行コマンドは [AGENTS.md](../AGENTS.md) と [開発手順](DEVELOPMENT.md) にあります。作業003以降はHOME・XDG・セッションバスを隔離し、umask 077で実行します。以下の13件の記録はv0.3.0時点の範囲で、作業003の追加結果は末尾に分けます。

| 試験名 | 確認したこと |
|---|---|
| native、draft、store | 旧形式の複数通読込、添付参照、草稿と管理マーカーの回帰 |
| engine | R01～R03。対象方向、手動・自動、無効、ヘッダー、複合条件、正規表現上限、停止と合成、移動先とコピー順 |
| filestore | R04～R06。選択、再帰、移動・コピー、再起動、取消、変更検出、書き込みの排他、複製外の拒否、自動イベント重複防止、1万通と100ルールの途中取消 |
| rules_import | R07～R10。ZIP、フォルダ、単体、文字コード、構文、壊れた入力、パス・CRC、未対応動作の保留 |
| migration | R11。同一設定、競合の選択、手編集、別ルールの順序、設定の世代管理 |
| editor | R06・R10。選択メールから作成、グループ追加、編集、複製・上下移動、保留の除外とフォルダ再指定 |
| filterui | R04・R07～R11。実際のダイアログで試行、取消、保存、再取込、適用、取り消し、危険な動作の保留、復元、再指定 |
| ui_ja、ui_en、ui_zh | 三言語でメイン画面、振り分けメニュー、一覧検索、草稿の作成・保存 |
| import_zip | Python の新規複製、上書き禁止、設定同時複製の指定、予約名・不正入力の拒否 |

Linux、GCC 14、Qt 6.8.2、オフスクリーンで CTest 13/13 が合格しました。英語と簡体字中国語は各264項目、未完了0件です。三言語でルール管理・編集・設定移行・判定画面を表示し、デモの新着を自動振り分けする経路を確認しました。Flatpak 用の構成ファイルを flatpak-builder で解析し、同梱対象のソースをホストで Release ビルドして三言語の起動試験を行いました。実際の Flatpak ランタイム内および Kubuntu 26.04 の KDE／Wayland では未確認です。

## 提供データによる追加確認

次は今回のデータ構成専用の任意試験です。汎用のルール取り込みには GUI を使用してください。

```bash
./build/debug/test_rules_import "$HOME/MailData.zip"
```

- 4アカウント中3件は空。残る1件を CP932 で解析し、From の部分一致19件・完全一致3件、Reply-To の部分一致1件を変換できました。23件の順序と移動先17か所を照合しました。条件ごとに合致・非合致の計46件をメモリ上で試験しました。
- 隔離した新規コピーで4アカウント、42フォルダ、354ファイル、5,757通を確認しました。添付1,347参照、HTML 3,773参照、参照切れ0、変換警告0でした。
- ルールのあるアカウントで「受信」とその配下3,112通を対象に試行しました。2,836通が一致し、保留0通、変更予定0通でした。一致分はすでに振り分け先にありました。ルールを仮に変換して読み取り専用で評価しました。実行済みの Windows 版との照合を代替するものではありません。
- 実在のメール、設定、アドレス、ルール名、独自フォルダ名は成果物に含めていません。画面の例は架空です。

## 対応範囲と残る検証

| 項目 | 現状 |
|---|---|
| ルールファイル | アカウント直下の filter.txt。UTF-8（BOM 有無）と CP932 を厳密に復号。1ファイル4 MiB、合計16 MiB、各1万ルールまで。古いバックアップと更新ログは対象外 |
| ZIP 読み取り | 単巻の通常 ZIP、非圧縮または Deflate、65,534項目まで。暗号化や ZIP64 は対象外。設定の読込時にメール本文・添付を展開しない |
| 条件・動作の変換 | 提供資料の部分一致・完全一致と移動に加え、認識できるヘッダー、本文、否定、グループ、コピー、マーク、既読、継続など。GG-Mail で新規作成可能な全条件を秀丸メールのテキスト表記から変換できるとは限らない |
| 未対応 | 意味が確定できない正規表現や命令、危険な動作を含む項目はルール単位の保留。構造や文字コードを確定できないファイルは保存を中止。原本は変更しない |
| 送受信 | 保存完了後の振り分け入口と二重適用防止を実装。実際の IMAP・SMTP、初回同期からの切り替えや障害後に未処理イベントを再配信する通信側の制御は未実装 |
| 復旧 | 1アカウントのローカル状態と取消記録を一緒に保存。設定と状態は別管理。旧データの未復元フラグは不明。外部での原本改変・欠損や端末故障からの復旧には別途バックアップが必要 |
| 追加で必要な試験 | Windows の対象版で一致順・停止位置・最終移動先を確認。実機の Flatpak ポータル、権限・中断と容量不足、KDE の右ドラッグ、画面倍率、大量データの応答性能を確認 |

## ソースの案内

- src/engine.cpp はルール検証と副作用のない判定を担当します。条件の対象と操作計画の形式は src/filters.hpp に記載しています。
- src/import.cpp が入力の検査と変換を行います。src/migration.cpp で前回の入力、ローカル編集、今回の設定を元の並び順で比較します。同名ルールは一つにまとめません。行の挿入や並べ替えを伴う再取り込みでは、採用側と順序を確認してください。
- src/filestore.cpp はアカウント別の状態管理を担当します。元ファイルの相対位置、レコード内容の照合値、同一レコードの通し番号で各メールを識別します。ローカルの移動・コピーで原本と添付を共用します。適用前に対象を再評価します。状態は1ファイルあたり128 MiBを上限とします。
- src/main.cpp、src/filterui.cpp、src/editor.cpp はメイン画面、確認・移行、ルール管理と編集を担当します。画面を閉じるときの保存・取消と、適用前の試行を区別しています。

## v0.4.0 作業003：保存先台帳の検証範囲

関連要件はF04・F05、回帰保護はF01～F03・F06～F07です。詳細設計本文は別途参照しておらず、正式指示書に収録された§04～05・10～11・16～19・25と§21～23・26の条件を実装・試験へ対応付けました。アプリの版は0.3.1のままです。

| 条件・設計節 | 実装 | account_storeの試験関数と確認内容 |
|---|---|---|
| A01・A02、§04～05・10～11 | application/storage_locator.hpp、adapters/account_registry.cpp、main.cpp | observationAndCancel：一覧・試行・新規候補の取消で副作用0、無印参照専用。registrationAndManaged：登録、再登録、再起動、P/A不変、重複表示なし、論理5フォルダ、managed草稿保存 |
| A09、§19・共通規約 | application/runtime_sources.hpp、draft.hpp、filters.hpp、main.cpp | deterministicRuntime：別スレッドにもID発行を注入し、旧草稿2件の重複なし・元のID表記・固定Date、旧ルールの保存時刻、managed草稿の固定Dateと再読込、終了後の依存先解除を確認 |
| F01～F03・F06～F07、§10～11 | filestore.cpp、filterui.cpp | legacyHistoryAndUndo：旧K・owner・メールID・元ファイル・ルール履歴・状態・folders.jsonを維持し、登録後の取消で元に戻る |
| A02・A09、§16～19・25 | account_registry.cpp | interruptionRecovery・interruptedManagedAppend：legacy/managed初回と既存bindingがあるmanaged追加の計12境界で子プロセスを終了。再確認なし・別Aへの飛び越しを拒否し、既存A/Pを再利用しても増殖なし |
| A09、§10～11・19 | account_registry.cpp、registry_io.cpp | changedEntities：複製P、ルート差し替え、旧フォルダ差し替えを拒否。invalidCandidates：同名相当・Unicode正規化衝突・不正UTF-8・予約名・リンクを自動採用しない |
| S08、§10～16・25 | registry_io.cpp、account_registry.cpp | strictJsonAndCorruption・schemaFailureMatrix：重複キーとエスケープ別名、入れ子、型・版・未知キー・件数上限・不正binding・I欠落を拒否し既存ファイルを保持 |
| S08、§10～16・25 | registry_io.cpp、filestore.cpp | concurrentRegistration：実プロセス2本を旧版で待ち合わせ、先行登録だけ確定し後発Conflict。changedDuringCommit：保存中の旧フォルダ差し替えでbinding不変。permissionsLocksAndAtomicity：排他、権限、ハードリンク、FIFO、ファイルサイズ制限による書込失敗と、rename前の不変・rename後の結果未確認を検証 |

既存13件は削除・緩和せず、account_storeを追加して必須14件とします。CIも同じ14名を照合します。初回登録の途中停止でmanifestだけが残った場合、本人の再確認を伴う既存Aの再開だけを許可します。実体不一致や破損を自動修復する試験ではありません。

A01は空・管理済み・無印非空のサービスと従来UI起動、A02はローカル登録・取消・再登録、A09は合成データと実体識別、S08は台帳保存境界の**部分確認**です。A02の通信登録と画面、A09の実環境間の運用、S08の実ディスク満杯・実機電源断は未確認です。書込失敗の実測にはRLIMIT_FSIZE、同期境界には障害注入を使い、実ディスク満杯を実施済みとはしません。

実メール・実設定・認証情報・日常利用の保管庫は使いません。デモ・自己試験は専用設定ルートと合成のID・時刻を使用します。作業003にはDNS・IMAP・SMTP・OAuth・保管庫の実装や照会経路を追加していません。実保管庫の隔離実機試験、KDE / Waylandでの新UI操作、実Flatpakは未実施で、後工程に残します。v0.4.0全体のA01～A10・S01～S10や正式版36項目の合格を意味しません。

2026年12月27日のローカル実測では、基点ff4daf5の一時コピーで13/13、作業003のDebugで14/14が成功しました。CI内の隔離CTestラッパーと同一JUnit照合もローカルで14/14成功しました。account_storeを除いたXML、skipped・failure・error・notrun・重複を付けたXMLはそれぞれexit 1、追加の成功試験はexit 0でした。元テストと元XMLは変更していません。

Flatpakの許可入力27ファイルについて階層・ソースとのバイト一致、既存先・リンクの拒否、準備モードのFlatpakコマンド呼出し0回を確認しました。収集入力だけからBUILD_TESTING=OFFのReleaseビルドと日英中の自己試験も成功しました。これはホストでのオフライン検証で、実Flatpak試験ではありません。人工の通常設定領域をinotifyで監視した3言語の自己試験では、open/access/modify/create/delete通知は0件でした。

環境はGCC 15.2.0、CMake/CTest 4.2.3、Qt 6.10.2、変更後のPython試験は3.14.4です。Qt 6.4実機の確認は未実施です。actionlintは未導入のため未実施で、PyYAMLによるYAMLと構造、全runのbash構文、実際のCTest/JUnit処理で代替検査しました。GitHub Actionsは未実施です。検証過程ではファイルシステムrootのUIDが名前空間で異なる環境を確認し、固定したroot FDの所有者を信頼基点にするよう修正しました。合成データの作成条件は指定のumask 077に統一しています。

## 作業003 レビュー修正①～⑥

今回の基準は作業003実装済みの `61d8a6286e9907017d82cc1dc5d6fdc753017179` です。mainとの差分20ファイル全体を今回の修正として扱いません。実データにはアクセスせず、同じDebugビルドに対してHOME・XDG・TMPDIR・セッションバスを毎回隔離し、CTest子プロセスのumaskを変更しました。

| umask | 修正前 | 修正後 | 修正後のCI同一JUnit照合 |
|---|---|---|---|
| 0077 | 14/14成功 | 14/14成功 | 成功 |
| 0022 | 14/14成功 | 14/14成功 | 成功 |
| 0002 | 13/14成功、filestore失敗 | 14/14成功 | 成功 |

0002の修正前プローブでは実効umask=0002、合成アカウント0775、合成ファイル0664、Account構築時のPermissionを今回実測しました。前回レビュー値の転記ではありません。修正後のfilestore単体も `ctest --preset debug -R '^filestore$' --no-tests=error --output-on-failure` を各条件で新規プロセスから3回ずつ実行し、9/9成功しました。必須CTest名は14件のままです。

| 指摘・設計条件 | 実装 | 実行した回帰試験と結果 |
|---|---|---|
| ① §04～05・16・18、A09 | filestore.cpp/hpp、draft.hpp、main.cpp、filterui.cpp | account_write_review.hppのstaleSelectionで修正前のwritable=true・交換先への草稿1件を検出。修正後は通常保存、ロック後/書込前/rename前×草稿/ルール/フォルダ/適用/取消の15交換、legacy/managed基盤交換、草稿フォルダ交換、既存ルール世代衝突を拒否。ui_ja/en/zhのWindow::checkで実保存ボタンの入力保持、旧新草稿不変、同名再読込時の自動選択禁止、復元後の通常1件保存を確認 |
| ② §05、A01・A09・S08 | account_registry.cpp、main.cpp、filterui.cpp | registry_review_cases.hppのisolatedInvalidCandidate / isolatedChangedLegacyで修正前の全体失敗・正常managedの書込不可を検出。修正後は危険Extra/交換Localを拒否し、正常側の草稿・ルール保存と再読込を確認。共有manifest/bindingと異常先のデータは不変 |
| ③ §05・11・25、A02・S08 | account_registry.cpp、registry_io.cpp/hpp | initialInstallationBoundaries / registrationWriteBoundaries / initialInstallationPublicationでI初回5境界、登録4ファイル×5境界、X公開3境界を検証。修正前の確定前中断後Reconfirm継続を検出し、修正後は明示再試行・確定済I/P/Aの維持を確認。competingInstallationPublicationは公開競合で他者I不変、missingInstallationIsProtectedは既存Xの空/lockのみ/過去I消失を拒否 |
| ④ §04～05・11・17、A02 | account_registry.cpp | sameNewCandidateIsConsumed / candidateAfterManifestInterruption / candidateBeforeManifestCanRetry / sameCandidateConcurrentRegistration。修正前の同候補再送による別Aを検出。修正後は同A・行数・revision・管理領域数を維持し、旧版再送はConflict、独立候補のみ追加、確定前再試行と確定後再送を確認 |
| ⑤ §10・18、A06の前提 | account_registry.cpp | unassignedDraftResolution / legacyAndManagedDraftResolution。修正前のK/drafts・未確定パスを検出。修正後はlegacyのbase=K/owner=元名とdrafts=A/drafts、managedのbase/owner=Aとdrafts=A/drafts、未登録drafts空を登録直後・再起動後に確認。旧履歴・取消の既存試験も維持 |
| ⑥ §16・23、S08 | test_filestore.cpp | mainがfixture作成前にumask 0077を設定。privateFixtureで生成時0700/0600を照合。permissionIsolationは対象Extraだけ0775にし、異常側の保存拒否・内容/件数/モード不変、正常Localの保存・適用・取消・草稿1件・再読込後の操作を確認 |

安全性を弱めて成功にせず、既存の厳格JSON・権限・所有・リンク・版照合とロック順を維持しました。表示文言4件は英語・簡体字中国語も更新しました。今回の許可入力は引き続き27ファイルで、新規テスト用ヘッダーは製品入力へ含めません。`bash -n`、新規入力先への`--prepare-input`、階層と元ソースのバイト一致、入力だけからのRelease/BUILD_TESTING=OFFビルド、日英中の自己試験3/3が成功しました。実Flatpakの実行・導入は行っていません。

A01・A02・A09・S08は上記の範囲だけの部分確認で、全受入完了ではありません。新規草稿方式の切替・併読などは作業008、通信設定以降は作業004以降に残します。GitHub Actions、実Flatpak、KDE/Wayland実画面、実容量不足、実電源断は未実施です。画面確認はoffscreenであり実画面の合格とは扱いません。
