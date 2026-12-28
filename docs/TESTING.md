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

## 作業003 再レビューR1～R6・FD消費

2026年12月27日。今回の基点は `426f09bfb8514f7618eaf4e04b2ed54f80e64448`（親 `61d8a6286e9907017d82cc1dc5d6fdc753017179`）です。前節の①～⑥とは別の修正記録です。対象版0.3.1、必須CTest14件、既存の判定・タイムアウトを維持しています。合成データ、一時HOME・全XDG・TMPDIR・到達しないセッションバス、offscreen、C.UTF-8を使用しました。

| 指摘・設計条件 | 修正前の今回実測 | 修正後の実装・試験と結果 |
|---|---|---|
| R1、§04～05・16・18・23 | legacy／managed×呼出し前／after-lockの4条件すべてで誤保存。不変0/4 | Selectionが実草稿先のFDを固定し、createDraftも同FDを使用。account_write_review.hppのselectedDraftDirectoryExchangeは4/4拒否・交換後のファイル内容不変4/4。missingLegacyDraftDirectoryは未作成から正常2通、競合3条件拒否、managedの未完成先を補修しないことを確認 |
| R2、§05・10～11 | M内改名の再作成あり／なしでretainedへ各1通誤保存。M外の既存条件は成功 | bindingの全実体と全候補を照合。registry_review_cases.hppのisolatedChangedLegacyでM内外×再作成有無×同locator／再生成4巡を実施。旧実体・交換先の保存0、正常第三保存先へ計16通、元メール・旧Kのルール／状態／履歴・manifest・binding不変 |
| R3、§04～05・11・17・25 | after-manifest中断後、A／元候補tokenの両方でbefore-lock交換先をbindingへ採用、誤binding計2 | 入口で確認した実体とFDを保持し、ロック後の実体で期待値を更新しない。interruptedLegacyRecoveryTargetの両経路でReconfirm、誤binding0・accounts追加0。元実体の明示再確認で同I/P/A・行数1・revision1を維持して復旧 |
| R4、§05・11・16・25 | 当初8交換条件中7条件で別Iを採用しmanifest／accounts／bindingを各1件確定。追加のロック後I書換では旧Iの設定と新Iが混在し、ディレクトリ交換ではmanifestだけ確定 | 親・stagingの元FDと発行Iを処理末尾まで保持。installationPublicationIdentityのafter-rename／before-publish／after-publish／before-publish-sync／writing-manifest×ディレクトリ交換／I書換の10条件すべてで後続確定0。公開後はUncertain。installationParentSyncFailure、既存の公開競合・I欠落拒否も成功 |
| R5、§04～05・18 | 実再読込ボタンで1回目は作成禁止、2回目は自動選択・作成可能 | Initial／Selected／AwaitSelectionを分離。Window::checkでF5のAction発火も確認し、ボタン・混在を含む13回×2巡、空一覧・読込失敗からの復帰・自動currentItemChangedを検証。内部状態と視覚選択とも解除状態を維持し、実マウス／キー選択後にだけ復帰。日英中成功 |
| R6、§16・18・25 | モーダル草稿画面内の再確認・結果確認操作0件 | 実際の再確認ボタン→対象変更の案内→Yes→本人の保存、結果確認ボタン、取消をWindow::checkで日英中実行。差出人・宛先・件名・本文・添付選択を保持。確定前拒否後の取消は追加0、再保存1、保存済み確認は各操作最終1、確認不能時も入力保持・再保存停止。draftResultConfirmationは確定後bad_alloc、欠損／内容変更／別inode同bytes／草稿交換の4拒否、確定前の未保存判定を確認 |
| FD、§04～05・16・18・23・25 | ウォームアップ後soft64では通常25/40・誤隔離15・保存0/2・移行画面構築不可。soft256では通常40・移行40・保存2/2 | main／filteruiはAccountReferenceの値を保持。選択・操作対象だけFD付きAccountを持ち、再構築と全書込検査を維持。forListingは列挙済Mailboxからの重複resolveを省くが、folders／reference／writableの検査は維持。lightweightReferencesで列挙後交換も拒否 |

R1の4条件はlegacy呼出し前、legacy after-lock、managed呼出し前、managed after-lockです。元と交換先の実体・ファイル内容を故意の交換後の状態と比較し、アプリによるEML追加・変更0を検査しました。既存のbefore-rename交換、親・管理領域交換、15通りのロック中交換もaccount_write_review::run経由で維持しています。

R2～R4・Resourceと追加の初回managed防御の独立プローブは19/19成功です。registry_review_cases::runAllからaccount_storeへ接続しています。newManagedInjectedAreaIsProtectedは、新managedの初回登録のafter-manifestでA/draftsを先回り生成した1条件を拒否し、注入データ不変・後続設定0を確認しました。既存プロファイルへのmanaged追加時に外部が領域を先回り生成する派生条件は未検証で、今回の追加防御の保証範囲に含めません。

FD試験は既存のui_ja自己試験がQApplication生成前に独立子プロセスを起動し、soft上限64／256の実効値、child hardとparent soft/hard不変を確認します。通常の起動・システム上限は変更しません。最終Debugの標準CTest（0002）の詳細ログで次を実測しました。

| soft上限 | 通常候補 | 実移行画面候補 | 誤隔離 | 先頭・末尾の保存／読戻し | 他の保存先 | 10巡のFD開始→終了 | 最大観測 |
|---|---|---|---|---|---|---|---|
| 64 | 40 | 40 | 0 | 2/2 | 38件、内容・実体・管理領域不変 | 19→19 | 21 |
| 256 | 40 | 40 | 0 | 2/2 | 38件、内容・実体・管理領域不変 | 19→19 | 21 |

同じ測定方法で更新・選択切替・草稿と実移行画面の取消を10巡しました。値は/proc/self/fdの件数で、計測用FDも毎回含めた観測値です。直接の隔離UI起動では両上限18→18・最大20でした。別の起動方法の数値を混ぜず、同じ経路の前後差0を判定します。低上限でも一覧後の交換拒否、R1、R2の旧実体と交換先の隔離、R5の待機を確認。R2注入後は正当な39候補だけを表示・移行候補とし、異常2件を除外し、正常第三先の保存と台帳不変を確認しました。transientDescriptorExhaustionとUI内の意図的EMFILEではResource分類・原因表示・解放後の同候補／正常選択復帰も成功しました。

修正前のcold起動ではsoft64で26/40・誤隔離14・保存0、続く移行画面構築でGWakeupのEMFILE異常終了も観測しました。上表の修正前25/15はQt移行画面ウォームアップ後の別測定です。前回報告の28/12を今回値として転記していません。

| 呼出し元umask | 基点の標準CTest | 最終修正後の標準CTest | 最終XMLの実CI checker | filestore単体 |
|---|---|---|---|---|
| 0077 | 14/14成功 | 14/14成功 | exit 0 | 3/3成功 |
| 0022 | 14/14成功 | 14/14成功 | exit 0 | 3/3成功 |
| 0002 | 14/14成功 | 14/14成功 | exit 0 | 3/3成功 |

最終のcmake設定・ビルドは成功。日本語UIの時間は順に12.1791／12.1852／12.1794秒で、既存20秒制限内です。英中も各成功。検証中に視覚選択解除を補強したため、補強後の同一Debugで3条件をすべて再実行した結果を上表へ記載しています。CIのPythonをそのまま抽出して各XMLに実行し、元を変えないXMLコピーの欠落・重複・notrun・skipped・failure・error・XML不備は各exit 1、追加成功はexit 0でした。CI定義、必須14名、linux-debugの権限・起動条件は変更していません。

配布入力は増減なしの27ファイルです。bash構文、新規先へのprepare-input、許可リスト・階層・元ソースとのバイト一致・余分なファイル0を確認し、その入力だけからRelease／BUILD_TESTING=OFFを設定・ビルドしました。test_*実行ファイルの混入はなく、日本語・英語・簡体字中国語の自己試験3/3が成功しました。新規製品ファイルはありません。翻訳は英中各279件、未完了0です。

GitHub Actions、実Flatpak実行・導入、KDE／Wayland実画面、Qt 6.4実機、実ディスク満杯・実電源断は未実施です。ホストのRelease・offscreen・障害注入の結果と区別します。実メール・実設定・認証情報・保管庫・外部通信は使用していません。A01・A02・A09・S08は今回の合成条件の部分確認で、v0.4.0全体の合格ではありません。作業004には進んでいません。

## 作業003 第3回レビュー①～⑧（2026年12月28日）

基点は `3c51dfd8b6ab057f062ffebf48f47d7fc31e893f`、親は `426f09bfb8514f7618eaf4e04b2ed54f80e64448` です。前節の実測の転記ではなく、この基点の保存コピーとビルド成果物を使って修正前を再現しました。開始時の作業ツリーとインデックスはクリーンです。版0.3.1、CTest必須14名、既存試験の判定と制限時間を維持します。すべて合成データでHOME・全XDG・TMPDIR・セッションバスを隔離し、offscreen・C.UTF-8で実行します。

| 指摘 | 今回の修正前実測 | 変更とCTestから呼ばれる回帰試験 |
|---|---|---|
| ① A02・A09・S08の部分確認 | 初回/追加×after-manifest/after-binding×直後/再生成の8判定中、対照2は保護、残る6は外部領域へ各1通。候補/Aの無確認再送は8/8受理 | `newManagedInjectedAreaIsProtected`：8/8参照専用、草稿/ルール拒否、marker不変、無確認再送拒否。`managedCompletionRecovery`：新10境界、完了記録なし旧領域の明示確認、未知キー拒否、完成済base/drafts交換4拒否。既存12中断条件も維持。`test_filterui`の`incompleteManagedMigrationTargets`：実移行画面8回で未確認A不在、正常Local候補6/6、共有初回設定未完了時はLocalも停止2/2 |
| ② A02・A09・S08の部分確認 | A+true APIを呼ぶ前に交換すると同locator/再生成locatorの2/2で別実体をbindingへ記録 | `recoveryConfirmationSnapshot`：同locatorのA、確認前再生成のA、有効な元候補×呼出し直前/before-lock/after-lockの9交換を拒否、誤binding0、一覧再読込でも旧確認を再利用しない。古い版・別対象の確認を拒否。`recoveryConfigurationSnapshot`：X同Iコピー/同XのI変更×呼出し直前/before-lock/after-lock/確定前の8交換も誤binding0。自己レビュー追加防御前にはX交換3/4で誤bindingを実測、I変種の追加防御前は独立未測定。元実体の再確認で同I/P/A・版・行数を維持 |
| ③ A01・S08の部分確認 | 日英中で警告後のキー追記が可能、添付変更可能、結果確認で追記前の1通だけを残して閉じた | `Window::check`：結果不明の全状態を共通制御。4入力欄のreadOnly・選択可と添付無効、実キー/入力メソッド確定イベントによる変更拒否、元5項目保持、元の1通だけを確認。確認不能は保持+再保存停止+取消。Qt 6.10ではreadOnlyだけの直接IMEイベントが入力を変更したためevent filterも追加。実クリップボードは使用しない |
| ④ S08の部分確認 | EML、台帳JSON、状態JSONそれぞれ同条件12回で誤確定4・誤削除4、確定後交換も通常成功 | `atomic_draft_review::run`、`atomic_registry_review::run`：各16条件（別内容/同bytes別inode、記録有無、新規/既存、確定前継続/例外・確定後・親同期後）を検査。各誤確定0・誤削除0、他者ファイル16/16保全。正常匿名FD確定・衝突拒否・旧値CAS維持。独立linkat/renameat EIO注入7条件も結果不明扱い。既存JSONのlink→rename間の同UID・ロック無視競合は未解決として合格に含めない |
| ⑤ A01・A09の部分確認 | 日英中でbadaddress→取消後、受信0・読込失敗1・作成不可、不要K作成あり、追加0 | `draftValidationBeforePreparation`、`Window::check`：検証/シリアライズを1回、管理領域作成前に実施。日英中で不正入力と正当内部作成後の失敗/取消は受信1・失敗0・作成可・追加0、不正入力時の管理領域0。外部交換時は参照を採用せず受信エラー・作成停止を維持 |
| ⑥ A01・A09・S08の部分確認 | 実fsync EIOを管理基盤親/legacy草稿公開後親の各1回×3言語で注入。6/6で追加0だが保存/再確認/結果確認がすべて無効 | `draftPreparationRecovery`、`Window::check`：2準備段階×再保存/取消/失敗継続/交換の8条件×3言語。失敗直後0・再確認だけ0、本人の再保存だけ最終1、他は0。独立実fsync EIO同条件6/6でも入力5項目保持・再確認可能・本人の保存で1。EML確定後の同期失敗は元記録の結果確認を優先し最終1・重複0 |
| ⑦ A01・A09の部分確認 | 日英中で1回再読込後の明示選択も失敗し、受信0・読込失敗1・作成不可 | `Window::check`：F5/ボタンの各1回で新一覧、操作停止・無選択を保ち、本人のマウス/キー選択後は受信1・失敗0・作成可。既存13回×2巡、自動シグナル、空/失敗復帰、登録済交換の隔離維持 |
| ⑧ A02・A09の部分確認 | 同locatorで改名後も旧tokenのまま、新名候補の登録がPermission | `renamedCandidateTokens`：同名同実体は安定、改名/旧名再作成/改名戻し/同名別実体では新token、旧token拒否。同候補再送/古版/並行、予約済A中断からの改名と古い確認拒否、元実体に戻した明示復旧を確認。二重A・別K誤結合0。登録済legacy改名のR2隔離を維持 |

2026年12月28日・第4回での呼称訂正：上表④の「台帳JSON」は共通台帳I/Oへの合成 `sample.json`、「状態JSON」は振り分けの `folders.json` です。過去の各16条件と実測件数はそのまま残しますが、実際の `accounts.json`・`manifest.json`・`state.json` や、最終照合後の切替区間の検証済み証拠にはしません。実際の `state.json` 16条件と最終境界24条件は次節に別記します。

今回の同期準備の記録は元操作が作成した親/子FDを保持し、参照照合と再同期後にだけ解除します。Accountのbase FDを複製して固定するため、flockはRAIIで明示解除し、コンストラクター途中の例外でもロックを残しません。入力エラー時の副作用、取消後の一覧、再保存、外部交換を組み合わせて検査します。④の確定後交換→③の結果確認拒否、⑥の準備失敗→⑤の取消後一覧復帰、⑧の改名→②の旧確認拒否も実行します。

追加の自己レビューでは、`confirmDraft`のハッシュ読取後の同期中に同inodeの内容を書き換えると基点は誤成功することも独立に実測しました。同期後のFDと名前の実体・サイズ・mtime/ctimeを読取後の値と再照合するよう修正し、`draftConfirmationSyncMutation`でファイル同期中の同サイズ変更・親同期中の同サイズ変更・サイズ変更の3条件をUncertainとして拒否、正常1条件を成功させています。fsyncは試験用リンクwrapperからのみ注入し、製品の注入経路を増やしません。

完了記録の公開後（after-rename/before-dir-sync/after-dir-sync）の中断はAPIがUncertainを返しますが、読取で正当な記録が見える場合は、元領域と親の同期・実体照合が先に完了しているためcompleteと判定します。記録未公開の中断は再確認待ちです。再起動後のこの違いとI/P/A不変も10境界で検査します。

既存JSONでは、一時名を検査した後の同UID・ロック無視のinter-syscall競合を完全防止できません。直接の同inode書換・最終検査後変更、mkdirからFD取得までの外部交換も一般の同UID操作に対する完全保証の対象外です。新規EML/JSONは匿名FDから確定し、注入した他者名に依存しません。所有が不確かな一時名は自動削除しないため、失敗時の隠しリンク/準備領域と試験一時領域の後始末警告が残る場合があります。一覧性能と試験後始末の改善は今回から分離した追加課題です。

最終版は入力検証例外の厳密な文言照合とproofのafter-dir-syncを追加した後に、Debugの設定・ビルドからやり直しました。同じ最終Debugに対する実測は次のとおりです。各XMLには実CIのPythonを抽出してそのまま実行しました。必須14件の欠落・重複・未実行・skip・failure・errorはありません。

| 呼出しumask | 基点CTest/JUnit | 最終CTest/JUnit | 最終filestore単体 | 最終ui_ja秒 |
|---|---|---|---|---|
| 0077 | 14/14、各exit 0 | 14/14、各exit 0 | 3/3 | 14.2816 |
| 0022 | 14/14、各exit 0 | 14/14、各exit 0 | 3/3 | 14.3008 |
| 0002 | 14/14、各exit 0 | 14/14、各exit 0 | 3/3 | 14.2723 |

英語UIは順に0.4443/0.4337/0.4380秒、簡体字中国語は0.5997/0.6095/0.6038秒です。既存のUI20秒、他60秒の制限は変更していません。判定強化前の同じ3条件も14/14でしたが、正式最終値は強化後の結果です。途中のBusy・UI参照同期・IME・新fixtureの比較失敗は原因を修正し、ログを保持しています。既存判定を緩めて成功と扱っていません。

最終CTestのui_jaでは、各umaskの子プロセス64/256とも通常一覧40・実移行候補40・誤隔離0、保存/読戻し2/2、他38件不変、10巡のFD開始19→終了19・最大21でした。親とhard上限は不変、R1/R2拒否・R5待機・一時FD不足の説明と解放後復帰も確認しました。直接起動の別focused測定は18→18・最大20であり、起動経路を混ぜず前後増加0を判定しています。全件分のFDを常駐させていません。

最終のbash構文、未作成先へのprepare-input、許可入力27ファイルの階層とソースbytes全一致・余分0、入力だけからのRelease/BUILD_TESTING=OFF設定・parallel 2ビルドが成功しました。test_*実行ファイルの混入は0、Release自己試験ja/en/zhは3/3成功、英中TSは各281件・未完了0です。新規製品ファイルはなく、許可リストの増減はありません。ホストQt 6.10.2の結果で、実Flatpak・KDE/Wayland・Qt 6.4実機・GitHub Actions・実容量不足/電源断は未実施です。A01/A02/A09/S08を今回の部分確認に限定し、作業004には進みません。

## 作業003 第4回レビューF1～F7（2026年12月28日）

基点 `498d41c54a2720faeafaed89c9fdfea5424ac0d9`、旧版比較の親 `3c51dfd8b6ab057f062ffebf48f47d7fc31e893f`。版0.3.1、既存14名・UI20秒／他60秒の制限、過去の回帰判定を維持します。開始時の作業ツリー・通常インデックスはクリーンでした。実データ・実設定・認証情報を使わず、各実行に新規のHOME・全XDG・TMPDIR・無効なセッションバスを用意し、offscreen・C.UTF-8で比較しました。

**F1・F2・F4・F5・F6・F7は今回の合成条件で修正を確認。F3は部分修正であり、マージ保留です。標準CTestの成功をF3完全解消の根拠にしません。**

| 指摘 | 修正前の今回実測 | 修正後と実行する回帰 |
|---|---|---|
| F1 | state.json／folders.json × 新規／既存 × before-write／before-renameの8条件：誤成功4・別更新消失4、Conflict4 | `read_snapshot_review::run`：8/8 Conflict、別更新消失0・誤成功0、再読取と本人の再操作で保全。同内容別inode／同inode内容変更4、undo競合2、current切替競合2、ルール中断3、5 MiB状態1も検査。保存判断の元の不存在／実体・内容を明示的にpublishへ渡す |
| F2 | K未作成選択後の外部作成：草稿拒否、ルール・フォルダ・処理済イベントを伴うapplyは外部領域へ書込み | `unconfirmedBaseAllWrites`：6入口で領域全体不変、外部書込み0。適用は変更0件でも実際のstate保存に到達。未作成Kでのundoは履歴前提のガードで停止するため、実undo保存の試験とはしない。既存の15交換条件と正常保存・適用・取消は維持 |
| F4 | M、Local、accounts × 同Account／再生成の6条件で初回対象親fsync1・EIO1・0通、取消後の2回目fsync0・誤成功1通 | `cancelledPreparationPersistentSync`：全6で初回も2回目も対象親fsync1・EIO1、継続中誤成功0・追加0。解除後の本人操作で新本文1通・読戻し、旧本文0。Receipt生存に頼らず毎書込で検証済み親子を再同期 |
| F5 | 旧版実生成managed 1／2／3件、正順・逆順とも復旧1/1・0/2・0/3。1件ではbinding inode再作成あり | 旧版生成と現版復旧の独立プログラムで1/1・2/2・3/3、Local含む2/2・3/3・4/4。版2／3／4とI/P/A・全元データ・binding bytes/inode不変。日常CTestはGit不要の6構成12復旧、中断3、破損peer／未確認binding混在2を検査 |
| F6 | 個別完了記録の未知キー／A不一致／欠落で利用可能0/3・0/3・2/3、正常先の実読書0/2・0/2・2/2 | 3条件とも正常Localと別managedの実草稿保存・読戻し2/2（計6/6）。異常先書込0・記録変更0。未知キーの明示登録はInvalid。共有I/accounts/binding/manifest/rootの5異常は全体保護、Resourceを局所破損扱いしない。実移行画面でも異常候補除外3/3・正常候補6/6 |
| F7 | 日英中の正常初回ルール保存でcurrent作成後に選択なし・受信0・本文なし・草稿無効。外部K先作成では保存してから選択解除 | `Window::checkReview04Rules`：日英中で正常初回／2回目とも同じ受信選択・受信1・本文表示・草稿有効・誤警告0。編集中のフォルダ作成後取消、内部作成後失敗も選択維持。外部作成／既存交換／自己作成後交換は領域保全・操作停止、再読込や自動シグナルで復帰せず実キー選択後だけ復帰 |

F4の実fsyncラッパーによるUI比較は管理領域の親と旧草稿の親 × 日英中の6条件です。基点は取消後の別画面で2回目sync0・警告0・誤成功1、修正後はsync1・警告1・0通、入力を保持して実Cancel、解除後の明示保存で新本文1通・旧本文0を確認しました。これとは別に標準UIの `checkReview04Drafts` は2準備段階 × 継続取消後回復／実体交換 × 3言語の12条件を検査します。元画面の再確認・結果確認と入力4欄＋添付の停止も既存試験で維持します。

### F3の標準試験と未解決境界の区別

既存 `atomic_draft_review` のEML16、`atomic_registry_review` のsample.json16・folders.json16を維持し、実際のstate.jsonにも新規／既存 × 同内容別inode／異内容 × 4段階の16条件を追加しました。新state16は正常4・中断4・Uncertain8、他者ファイル保全16/16、誤確定0・誤削除0です。これらの段階は最終照合後のrename直前とは別です。実台帳登録の既存中断試験と、ルール切替・履歴・取消も維持します。

`final_boundary_probe::run` はtest_account_storeだけのrenameatラッパーで、**最終照合が終了した後・実renameat前**へ直接介入します。台帳共通I/O（sample.json）／振り分け（folders.json） × 無介入／確定元交換／宛先交換 × 同bytes別inode／異内容 × 継続／中断の24条件。修正前後とも、誤確定4・他者inodeの最終名からの削除4・別更新消失4・誤成功4が残りました。返却成功8のうち正当な正常継続は4、残る4は宛先上書きの誤成功です。確定元交換4は誤確定後Uncertain、確定前中断12は最終名と別更新を保全しました。「削除4」はrenameの宛先上書きであり例外後cleanupではありません。KNOWN-LIMITを検査する試験のexit 0を修正完了と読み替えません。

読込み時の証拠、link後の再照合、匿名FD・新規限定公開を強化しましたが、既存名の最終check→renameは原子的CASではありません。同UIDで共有ロックに参加しない別処理との競合に、共有lock・事前stat・事後Uncertainだけでは要求保証を満たせません。現形式でこの区間を残す案、不変世代と変更可能なcurrent（同じ問題をポインタへ移すだけ）、追記専用の不変記録と競合分岐を保持する案を開発手順で比較します。保証をlock参加者だけに狭める変更も非互換移行も行っていません。

異常時は自動再実行・他者ファイルの削除・巻戻しを行わず、競合する処理を止め、バックアップを確保して実体・旧内容・世代連鎖・紐付けを確認し、本人が再選択します。所有不明の隠しリンク・孤立世代を自動採用／削除しません。既に上書きで失われた別更新は保存先だけから復元できるとは限らず、外部側の保持コピー等が必要です。F3の保証範囲／形式と旧版共存の設計判断を終えるまでマージ保留を維持します。

### 最終の全件・反復・配布入力検証

製品コードと追加試験を固定してDebugの設定・ビルドを順に実行し、両方exit 0でした。同一Debugの結果は次のとおりです。時間はtestcase時間の合計で、CTest実行全体の壁時計時間とは分けます。各XMLはその時点のCIにあるPythonを抽出して同じ判定を実行しました。

| 起動umask | 基点CTest/JUnit | 最終CTest/JUnit | 基点合計秒 | 最終合計秒 | 最終ui_ja秒 | filestore単体 |
|---|---|---|---|---|---|---|
| 0077 | 14/14、各exit 0 | 14/14、各exit 0 | 21.5025 | 27.5482 | 14.4985 | 3/3 |
| 0022 | 14/14、各exit 0 | 14/14、各exit 0 | 21.5023 | 26.5591 | 14.5607 | 3/3 |
| 0002 | 14/14、各exit 0 | 14/14、各exit 0 | 21.6035 | 26.5979 | 14.5439 | 3/3 |

必須14名の欠落・重複・未実行・skip・failure・errorはありません。filestoreは3条件×各3回で9/9成功。JUnit判定の確認用コピーでは欠落・重複・notrun・skipped・failure・error・XML不備は各exit 1、追加成功試験はexit 0でした。元XMLとCI定義は変更していません。

最終各maskの日本語UI子プロセスはsoft64／256それぞれ、通常40・実移行候補40・誤隔離0・保存/読戻し2/2・他38件不変。10巡のFD開始19→終了19・最大21、継続増加0を実測しました。親・hard上限不変、R1/R2拒否・R5待機、一時枯渇のResource説明と解放後復帰も維持しました。Release直接起動では同じ2条件が18→18・最大20で、起動経路別の値として記録します。

日英中の最終ルール画面は各7操作（正常2回、外部作成、既存交換、内部作成後失敗、フォルダ作成後取消、自己作成後交換）計21操作を各maskで通過しました。外部条件のログのinbox/body/composeは、その後の本人の実キー選択による復帰後の値です。それより前の無選択・操作停止・再読込や自動シグナルでの復帰禁止は別のassertで検査し、`auto-return=blocked`と記録しています。

配布入力のbash構文・prepareはexit 0、27ファイルの階層と元ソースbytes全一致、欠落・余分0。新規2ファイルはテスト用headerなので製品allowlist増減はありません。入力だけからRelease/BUILD_TESTING=OFFの設定・parallel 2ビルドと日英中自己試験3/3が成功しました。英中TSは各281件・未完了0、QM2件を生成。Qt 6.10.2、版0.3.1です。

最終全件ログは各maskにQTemporaryDirのread-only領域後始末警告1件、offscreen plugin診断498件を含みます。後者は表示機能の診断であり、試験の成功と実画面の未確認を区別します。Release3言語の後始末警告は0件、plugin診断はja195/en125/zh125件でした。合格のための試験削除・緩和やtimeout延長は行っていません。途中の統合失敗は、検証前の空ルール世代作成、移行の別Selection、未完了peer下のA+true再送受理を製品側で修正し、元の判定を維持しました。新UI試験のフォルダ追加ではmarkの初期動作からmoveを実際に選んでから操作し、交換markerをEML通数へ含めない集計に修正しました。

最終境界の追加残存物計測は修正前後とも同じでした。24最終名は自身/旧値/他者inode各8、保持コピーは元source8・旧宛先8、残存tmpは中断時だけ計12（自身8・他者4）。すべてprivate regular file、inode・bytes・種別・件数を照合しました。これはF3の非ゼロ残件を可視化する試験であり、データ保全の完全合格ではありません。

実KDE Plasma/Wayland、Qt 6.4実機、実Flatpak、GitHub Actions、実容量不足・電源断は未実施です。offscreen、ホストRelease、障害注入と区別します。F3の方式判断と再レビューが必要で、作業004へは進んでいません。
