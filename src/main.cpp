#include "filterui.hpp"
#include "generation_migration.hpp"
#include "generation_ui.hpp"
#ifdef GG_GENERATION_UI_TEST
#include "legacy_fixture.hpp"
#endif
#include <QMouseEvent>
#include <QKeyEvent>
#include <QInputMethodEvent>
#include <QInputDialog>
#include <QComboBox>
#include <dirent.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <QToolButton>
#include <QSaveFile>
#include "ui_mainwindow.h"

#include <QAction>
#include <QApplication>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLibraryInfo>
#include <QLocale>
#include <QMenuBar>
#include <QMessageBox>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <QTranslator>
#include <QTimer>

#include <iostream>
#include <map>
#include <set>
#include <QTreeWidgetItemIterator>
#include <memory>

namespace fs = std::filesystem;
static QString text(const std::string& value) { return QString::fromStdString(value); }
static QString display(const fs::path& p) { return text(p.string()); }

static QString localDate(const std::string& header) {
    const auto original = text(header);
    auto parsed = QDateTime::fromString(original, Qt::RFC2822Date);
    if (!parsed.isValid()) return original;
    return QLocale().toString(parsed.toLocalTime(), QLocale::ShortFormat);
}

static QString language(QString tag) {
    auto code = tag.toLower().replace('_','-').section('-', 0, 0);
    if (code == "en" || code == "zh") return code;
    return "ja";
}

class DraftInputGuard final : public QObject {
    bool frozen_=false;
public:
    explicit DraftInputGuard(QObject* parent):QObject(parent) {}
    void setFrozen(bool value) {frozen_=value;}
protected:
    bool eventFilter(QObject*,QEvent* event) override {
        // Some text editors accept a directly delivered input-method commit
        // even while read-only. Block insertion/drop events as well, while
        // leaving selection, navigation and copying available.
        return frozen_&&(event->type()==QEvent::InputMethod||event->type()==QEvent::Drop||
            event->type()==QEvent::DragEnter||event->type()==QEvent::DragMove);
    }
};

class Window final : public QMainWindow {
    Q_OBJECT
    Ui::MainWindow ui;
    fs::path root;
    std::shared_ptr<gg::registry::StorageLocator> locator;
    std::function<QDateTime()> now;
    std::vector<mail::Folder> directories;
    std::map<fs::path,gg::AccountReference> selections;
    std::shared_ptr<gg::Account> selectedAccount;
    std::optional<gg::AccountReference> selectedReference;
    enum class SelectionState { Initial, Selected, AwaitSelection };
    SelectionState selectionState=SelectionState::Initial;
    gg::registry::Checkpoint operationCheckpoint;
    bool selectionInput=false;
    mail::Batch batch;
    QAction *compose = nullptr;
    QMenu *fileMenu = nullptr;
    bool demo;
    int folder = -1;

    QString accountLabel(const fs::path& account) {
        return demo && account.filename() == "Local" ? tr("ローカル") : display(account.filename());
    }
    QString label(const mail::Folder& f) {
        auto name = f.path.filename().string();
        if (f.path.parent_path() == f.account) {
            if (name == "受信") return tr("受信");
            if (name == "送信済み") return tr("送信済み");
            if (name == "草稿") return tr("草稿");
            if (name == "未送信") return tr("未送信");
            if (name == "ゴミ箱") return tr("ゴミ箱");
            if (name == "User") return tr("ユーザーフォルダ");
        }
        return text(name);
    }
    enum class Operation { Manage, Seed, Import, ImportFolder, Preview, Selected, Folder, Tree,
                           Undo, Restore, InboxDemo, SentDemo };
    QMenu* filters=nullptr;
    QPoint dragStart;
    bool dragging=false;
    QList<gg::Row> records;
    void invalidSelection(bool resource=false) {
        selectionState=SelectionState::AwaitSelection;
        load(nullptr);
        reload();
        filters->aboutToShow();
        ui.statusbar->showMessage(resource?
            tr("利用できるファイル数が不足しています。他の処理を閉じて再試行してください。"):
            tr("選択していた保存先が変更されました。一覧で保存先を選び直してください。"));
    }
    bool canStart(const std::shared_ptr<gg::Account>& target) {
        try {
            if(target&&target->writable()&&selectedReference&&target->reference()==*selectedReference)return true;
            if(!locator->format2()&&mail::managed(root)){
                ui.statusbar->showMessage(tr("旧形式は読み取り専用です。設定から別の保存先へ移行してください。"));
                return false;
            }
        }catch(const gg::registry::Error& e){
            if(e.code==gg::registry::Code::Resource){invalidSelection(true);return false;}
        }
        invalidSelection();
        return false;
    }
    void filterAction(Operation op,const QString& dest={}) {
        if(folder<0||selectionState!=SelectionState::Selected)return;
        const auto selected=selectedAccount;
        const auto before=selectedReference;
        bool syncResource=false;
        auto syncOwned=[&] {
            if(!selected||!before||selectionState!=SelectionState::Selected||selectedAccount!=selected||
                !selectedReference||!(*selectedReference==*before))return;
            const auto found=selections.find(selected->account);
            if(found==selections.end()||!(found->second==*before))return;
            try {
                if(const auto verified=selected->ownedReference(*before)) {
                    found->second=*verified;selectedReference=*verified;
                }
            }catch(const gg::registry::Error& error){syncResource=error.code==gg::registry::Code::Resource;}
            catch(...){ /* Keep the original selection evidence on failure. */ }
        };
        try {
            const auto f=directories.at(folder);
            if(!selected)return;
            auto& account=*selected;
            gg::Query query{display(f.path.lexically_relative(f.account))};
            if(op!=Operation::Preview&&!canStart(selected))return;
            if(op==Operation::Import||op==Operation::ImportFolder){
                QString file=op==Operation::Import?
                    QFileDialog::getOpenFileName(this,tr("秀丸メールから移行"),{},tr("設定または ZIP (*.txt *.TXT *.zip *.ZIP)")):
                    QFileDialog::getExistingDirectory(this,tr("設定のあるフォルダを選択"));
                if(!file.isEmpty())gg::migrate(this,account,query,file);
            }else if(op==Operation::Undo)gg::undo(this,account);
            else if(op==Operation::Restore)gg::restore(this,account);
            else if(op==Operation::Manage)gg::editRules(this,account,query,account.book());
            else if(op==Operation::Seed) {
                const auto index=ui.messages->currentRow();
                if(index<0)return;
                auto& seed=records.at(ui.messages->item(index,0)->data(Qt::UserRole).toInt()).msg;
                gg::editRules(this,account,query,account.book(),&seed,dest);
            }else if(demo&&(op==Operation::InboxDemo||op==Operation::SentDemo)){
                sampleArrival(op==Operation::SentDemo,true);
                return;
            }else{
                if(op==Operation::Selected) {
                    for(auto idx:ui.messages->selectionModel()->selectedRows())
                        query.ids.insert(records.at(idx.data(Qt::UserRole).toInt()).id);
                    if(query.ids.isEmpty())return;
                }
                query.recursive=op==Operation::Tree;
                gg::showPreview(this,account,query,account.book(),op!=Operation::Preview);
                if(op==Operation::Preview)return;
            }
            syncOwned();if(syncResource)throw gg::registry::Error(gg::registry::Code::Resource);
            reload();
        } catch(const gg::registry::Error& error) {
            syncOwned();
            if(error.code==gg::registry::Code::Uncertain){
                invalidSelection();
                QMessageBox::warning(this,"GG-Mail",tr("保存結果が不明です。保存先と履歴で結果を確認してください。"));
                return;
            }
            QMessageBox::warning(this,"GG-Mail",syncResource||error.code==gg::registry::Code::Resource?
                tr("利用できるファイル数が不足しています。他の処理を閉じて再試行してください。"):
                tr("処理できません。入力ファイル、設定、フォルダの変更やアクセス権を確認し、再読み込みしてください。"));
            reload();
        } catch(...) {
            syncOwned();
            QMessageBox::warning(this,"GG-Mail",tr("処理できません。入力ファイル、設定、フォルダの変更やアクセス権を確認し、再読み込みしてください。"));
            reload();
        }
    }
    void setupFilters() {
        filters=menuBar()->addMenu(tr("振り分け"));
        filters->setObjectName("filters");
        auto add=[&](QString title,Operation op){
            auto a=filters->addAction(title);
            connect(a,&QAction::triggered,this,[this,op]{filterAction(op);});
            connect(filters,&QMenu::aboutToShow,this,[this,a,op]{
                a->setEnabled(folder>=0&&(op==Operation::Preview||compose->isEnabled())&&
                    (op!=Operation::Seed||ui.messages->currentRow()>=0)&&
                    (op!=Operation::Selected||ui.messages->selectionModel()->hasSelection()));
            });
            return a;
        };
        auto manager=add(tr("ルール管理…"),Operation::Manage);
        manager->setObjectName("manageRules");
        auto seed=add(tr("選択メールからルールを作成…"),Operation::Seed);
        add(tr("秀丸メールから移行（ZIP・filter.txt）…"),Operation::Import)->setObjectName("importRules");
        add(tr("フォルダからルールを移行…"),Operation::ImportFolder);
        filters->addSeparator();
        add(tr("フォルダで試行…"),Operation::Preview);
        auto selected=add(tr("選択メールを振り分け…"),Operation::Selected);
        add(tr("フォルダを一括振り分け…"),Operation::Folder);
        add(tr("サブフォルダを含めて振り分け…"),Operation::Tree);
        filters->addSeparator();
        add(tr("直前の振り分けを取り消す…"),Operation::Undo);
        add(tr("過去のルールを復元…"),Operation::Restore);
        if(demo){
            filters->addSeparator();
            add(tr("デモ受信を追加"),Operation::InboxDemo);
            add(tr("デモ送信済みを追加"),Operation::SentDemo);
        }
        auto quick=new QToolButton(this);
        quick->setObjectName("filtersButton");
        quick->setText(tr("振り分け"));
        quick->setMenu(filters);quick->setPopupMode(QToolButton::InstantPopup);
        ui.commands->insertWidget(2,quick);
        ui.messages->viewport()->installEventFilter(this);
        ui.messages->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(ui.messages,&QWidget::customContextMenuRequested,this,[=,this](QPoint pos){
            if(dragging||folder<0||!compose->isEnabled())return;
            QMenu menu(this);
            if(ui.messages->currentRow()>=0){
                seed->setEnabled(true);selected->setEnabled(true);
                menu.addAction(seed);menu.addAction(selected);
            }
            manager->setEnabled(true);
            menu.addAction(manager);
            menu.exec(ui.messages->viewport()->mapToGlobal(pos));
        });
    }
    bool eventFilter(QObject* obj,QEvent* event) override {
        if((obj==ui.folders||obj==ui.folders->viewport())&&
           (event->type()==QEvent::MouseButtonPress||event->type()==QEvent::KeyPress)) {
            // Scope explicit selection to the synchronous input dispatch. A
            // later automatic currentItemChanged signal cannot release a wait.
            const bool previous=selectionInput;selectionInput=true;
            obj->removeEventFilter(this);
            QApplication::sendEvent(obj,event);
            obj->installEventFilter(this);selectionInput=previous;
            return true;
        }
        if(obj==ui.messages->viewport()&&compose->isEnabled()&&folder>=0){
            if(event->type()==QEvent::MouseButtonPress){
                auto e=static_cast<QMouseEvent*>(event);
                dragging=false;
                dragStart=e->button()==Qt::RightButton&&ui.messages->indexAt(e->pos()).isValid()?
                          e->pos():QPoint(-1,-1);
            }else if(event->type()==QEvent::MouseMove){
                auto e=static_cast<QMouseEvent*>(event);
                if((e->buttons()&Qt::RightButton)&&dragStart.x()>=0&&
                   (e->pos()-dragStart).manhattanLength()>=QApplication::startDragDistance()) {
                    dragging=true;ui.messages->viewport()->setCursor(Qt::DragCopyCursor);
                    return true;
                }
            }else if(event->type()==QEvent::MouseButtonRelease&&dragging){
                auto e=static_cast<QMouseEvent*>(event);
                ui.messages->viewport()->unsetCursor();
                auto target=ui.folders->itemAt(ui.folders->viewport()->mapFromGlobal(e->globalPosition().toPoint()));
                if(target&&target->data(0,Qt::UserRole).isValid()){
                    auto f=directories.at(target->data(0,Qt::UserRole).toInt());
                    if(f.account==directories.at(folder).account)
                        filterAction(Operation::Seed,display(f.path.lexically_relative(f.account)));
                }
                dragging=false;
                return true;
            }
        }
        return QMainWindow::eventFilter(obj,event);
    }
    // Synthetic post-commit driver. This is never reached with a user mailbox.
    void sampleArrival(bool sent,bool notify) {
        mail::ensure(demo);
        auto a=root/"Local";
        auto folder=a/(sent?"送信済み":"受信");
        auto event=gg::uuid();
        auto file=folder/(event.toStdString()+".txt");
        QSaveFile out(display(file));
        mail::ensure(out.open(QIODevice::WriteOnly));
        QByteArray raw=sent?"\f! w:1\r\n":"\f! r:1\r\n";
        raw+="X-TuruKame-Charset: UTF-8\r\nFrom: billing@example.org\r\nReply-To: office@example.org\r\nTo: me@example.org\r\nSubject: ";
        raw+=tr("請求書のご案内").toUtf8()+"\r\nDate: "+now().toString(Qt::RFC2822Date).toUtf8()+
             "\r\n\r\n"+tr("デモメールです。実際の送受信は行いません。").toUtf8();
        mail::ensure(out.write(raw)==raw.size()&&out.commit());
        if(!notify)return;
        gg::Account account(a,locator);
        const auto source=display(folder.filename());
        int errors=0;
        for(const auto& item:account.rows({source},errors)){
            if(item.msg.file!=file)continue;
            account.onCommit(sent?gg::Account::Event::AcceptedSent:gg::Account::Event::NewInbox,item.id,event);
            const auto where=account.state()["items"].toObject().value(item.id).toObject()["folder"].toString(source);
            ui.search->clear();refresh(a/where.toStdString(),file);
            return;
        }
        mail::ensure(false);
    }

    void preview(int row) {
        ui.body->clear();
        if (row < 0 || row >= ui.messages->rowCount()) return;
        const auto& record = records.at(ui.messages->item(row, 0)->data(Qt::UserRole).toUInt());
        const auto& m = record.msg;
        QStringList lines;
        for (const auto& line : {tr("件名") + "  " + text(m.subject), tr("差出人") + "  " + text(m.from),
                                 tr("宛先") + "  " + text(m.to), tr("日時") + "  " + localDate(m.date)})
            lines << line;
        if (record.state.size()>3) lines << gg::describe(record.state);
        for (const auto& file : m.attachments)
            lines << tr("添付") + "  " + display(file.is_absolute() ?
               file.lexically_relative(directories.at(folder).account) : file);
        if (!m.html.empty()) lines << tr("HTML版あり（自動表示しません）");
        if (m.missing) lines << tr("見つからない参照先が %1 件あります。").arg(qulonglong(m.missing));
        if (m.lossy) lines << tr("文字コードを確認してください。");
        ui.body->setPlainText(lines.join('\n') + "\n\n" + text(m.body));
    }
    void rows(const fs::path& selected = {}) {
        const QString term = ui.search->text().trimmed();
        int focus = 0;
        {
            QSignalBlocker lock(ui.messages);
            ui.messages->setRowCount(0);
            for (unsigned i = 0; i < records.size(); ++i) {
                const auto& m = records.at(i).msg;
                if (!term.isEmpty() && !text(m.subject).contains(term, Qt::CaseInsensitive)
                    && !text(m.from).contains(term, Qt::CaseInsensitive)) continue;
                int row = ui.messages->rowCount();
                ui.messages->insertRow(row);
                auto *subject = new QTableWidgetItem(m.subject.empty() ? tr("（件名なし）") : text(m.subject));
                const auto& state=records.at(i).state;
                if(state["mark"].toBool())subject->setText("★  "+subject->text());
                if(state.contains("read")&&!state["read"].toBool()) {
                    auto font=subject->font();font.setBold(true);subject->setFont(font);
                }
                QColor color(state["color"].toString());
                if(color.isValid())subject->setForeground(color);
                subject->setData(Qt::UserRole, i);
                ui.messages->setItem(row, 0, subject);
                ui.messages->setItem(row, 1, new QTableWidgetItem(text(m.from)));
                ui.messages->setItem(row, 2, new QTableWidgetItem(localDate(m.date)));
                if (m.file == selected) focus = row;
            }
        }
        if (ui.messages->rowCount()) ui.messages->setCurrentCell(focus, 0);
        else ui.body->clear();
        auto summary = tr("表示 %1 通  /  合計 %2 通").arg(ui.messages->rowCount())
                            .arg(qulonglong(records.size()));
        if (batch.errors)
            summary += "    " + tr("読込失敗 %1 ファイル").arg(qulonglong(batch.errors));
        ui.statusbar->showMessage(summary);
    }
    void load(QTreeWidgetItem *item, const fs::path& selected = {},bool explicitSelection=false) {
        if(!item){QSignalBlocker blocker(ui.folders);ui.folders->clearSelection();ui.folders->setCurrentItem(nullptr);}
        folder = -1;
        selectedAccount.reset();
        selectedReference.reset();
        batch = {};
        records.clear();
        QString failureNotice;
        compose->setEnabled(false);
        ui.compose->setEnabled(false);
        if (item && item->data(0,Qt::UserRole).isValid()) {
            try {
                const auto index=item->data(0,Qt::UserRole).toInt();
                const auto& f=directories.at(index);
                auto account=std::make_shared<gg::Account>(selections.at(f.account),locator,
                    [this](const char* stage){if(operationCheckpoint)operationCheckpoint(stage);});
                int errors=0;
                records=account->rows({display(f.path.lexically_relative(f.account))},errors);
                const auto reference=account->reference();
                const bool targetWritable=account->writable();
                batch.errors=errors;
                folder=index;
                selectedAccount=std::move(account);
                selectedReference=reference;
                if(explicitSelection||selectionState==SelectionState::Initial)
                    selectionState=SelectionState::Selected;
                const bool writable=selectionState==SelectionState::Selected&&targetWritable;
                compose->setEnabled(writable);
                ui.compose->setEnabled(writable);
            } catch (const gg::registry::Error& error) {
                ++batch.errors;
                if(error.code==gg::registry::Code::Resource)
                    failureNotice=tr("利用できるファイル数が不足しています。他の処理を閉じて再試行してください。");
                else selectionState=SelectionState::AwaitSelection;
            } catch (...) { ++batch.errors;selectionState=SelectionState::AwaitSelection; }
        }
        rows(selected);
        if(!failureNotice.isEmpty())ui.statusbar->showMessage(failureNotice);
    }
    void refresh(const fs::path& target = {}, const fs::path& selected = {}) {
        auto chosen = target;
        if (chosen.empty() && folder >= 0) chosen = directories.at(folder).path;
        // The value was checked when the user selected the row. Reopening a
        // stale selection here would abort before the new list is constructed.
        const auto previous=selectedReference;
        QSignalBlocker blocker(ui.folders);
        ui.folders->clear();
        QTreeWidgetItem *first = nullptr, *focus = nullptr;
        std::map<fs::path, QTreeWidgetItem*> nodes;
        directories.clear();
        selections.clear();
        selectedAccount.reset();
        int reviewCount=0,failedCount=0;
        for(const auto& box:locator->list()){
            const auto& a=box.account;
            if(box.needsReview){++reviewCount;continue;}
            try {
                // Keep only values for unselected rows. Temporary enumeration
                // handles close before the next candidate is opened.
                auto [reference,names]=gg::Account::listEntry(box,locator);
                selections.emplace(a,std::move(reference));
                for(const auto& top:mail::topNames)
                    for(const auto& name:names)
                        if(name==text(top)||name.startsWith(text(top)+"/"))
                            directories.push_back({a,a/name.toStdString()});
            }catch(const gg::registry::Error& error){
                if(error.code==gg::registry::Code::Resource)throw;
                ++reviewCount;
            }catch(const std::exception&){++failedCount;}
        }
        for (int i = 0; i < int(directories.size()); ++i) {
            const auto& f = directories[i];
            if (!nodes.contains(f.account)) {
                auto *account = new QTreeWidgetItem(ui.folders, {accountLabel(f.account)});
                account->setFlags(account->flags() & ~Qt::ItemIsSelectable);
                nodes.emplace(f.account, account);
                account->setExpanded(true);
            }
            auto *item = new QTreeWidgetItem(nodes.at(f.path.parent_path()), {label(f)});
            item->setData(0, Qt::UserRole, i);
            nodes.emplace(f.path, item);
            if (!first) first = item;
            const bool sameSelection=!previous||selections.at(f.account)==*previous;
            if(chosen==f.path&&sameSelection&&selectionState!=SelectionState::AwaitSelection)focus=item;
        }
        if(!focus&&selectionState==SelectionState::Initial)focus=first;
        if(previous&&!focus)selectionState=SelectionState::AwaitSelection;
        if (focus) {
            ui.folders->setCurrentItem(focus);
            ui.folders->scrollToItem(focus);
        }else {ui.folders->clearSelection();ui.folders->setCurrentItem(nullptr);}
        load(focus, selected);
        if (directories.empty()) ui.statusbar->showMessage(tr("表示できるメールフォルダがありません。"));
        if(reviewCount||failedCount)ui.statusbar->showMessage(tr("再確認が必要な保存先 %1 件、読込失敗 %2 件").arg(reviewCount).arg(failedCount));
        if(selectionState==SelectionState::AwaitSelection)ui.statusbar->showMessage(tr("選択していた保存先が変更されました。一覧で保存先を選び直してください。"));
    }
    void reload() {
        try { refresh(); }
        catch (const gg::registry::Error& error) {
            if(selectionState!=SelectionState::Initial)selectionState=SelectionState::AwaitSelection;
            load(nullptr);
            ui.statusbar->showMessage(error.code==gg::registry::Code::Resource?
                tr("利用できるファイル数が不足しています。他の処理を閉じて再試行してください。"):
                tr("フォルダを読み込めません。"));
        }
        catch (...) {
            if(selectionState!=SelectionState::Initial)selectionState=SelectionState::AwaitSelection;
            load(nullptr);ui.statusbar->showMessage(tr("フォルダを読み込めません。"));
        }
    }
    void newDraft() {
        if (folder < 0) return;
        auto account = directories.at(folder).account;
        auto selected=selectedAccount;
        if(!selected||selectionState!=SelectionState::Selected)return;
        gg::AccountReference editingTarget;
        try {if(!canStart(selected))return;editingTarget=selected->reference();}
        catch(const gg::registry::Error& error) {
            QMessageBox::warning(this,tr("保存できません"),error.code==gg::registry::Code::Resource?
                tr("利用できるファイル数が不足しています。他の処理を閉じて再試行してください。"):
                tr("保存先を確認できません。入力内容を保持しています。対象を復旧してから再確認してください。"));
            return;
        }
        QDialog dialog(this);
        dialog.setWindowTitle(tr("新規草稿"));
        dialog.resize(650, 460);
        auto *form = new QFormLayout(&dialog);
        auto *from = new QLineEdit(&dialog);
        auto *to = new QLineEdit(&dialog);
        auto *subject = new QLineEdit(&dialog);
        auto *body = new QPlainTextEdit(&dialog);
        DraftInputGuard inputGuard(&dialog);
        for(auto* edit:{from,to,subject})edit->installEventFilter(&inputGuard);
        body->installEventFilter(&inputGuard);
        from->setObjectName("draftFrom");
        to->setObjectName("draftTo");
        subject->setObjectName("draftSubject");
        body->setObjectName("draftBody");
        auto *attach = new QPushButton(tr("添付を選択（1件、10 MiBまで）"), &dialog);
        attach->setObjectName("draftAttachment");
        QString file;
        from->setPlaceholderText(tr("任意・半角のメールアドレスを1件"));
        to->setPlaceholderText(from->placeholderText());
        auto *destination = new QLabel(&dialog);
        form->addRow(tr("保存先"), destination);
        destination->setTextFormat(Qt::PlainText);
        destination->setText(accountLabel(account) + " / " + tr("草稿"));
        form->addRow(tr("差出人"), from);
        form->addRow(tr("宛先"), to);
        form->addRow(tr("件名"), subject);
        form->addRow(tr("本文"), body);
        form->addRow(attach);
        connect(attach, &QPushButton::clicked, &dialog, [&] {
            if (!file.isEmpty()) {
                file.clear();
                attach->setText(tr("添付を選択（1件、10 MiBまで）"));
                return;
            }
            file = QFileDialog::getOpenFileName(&dialog, tr("添付ファイルの選択"),{},{},nullptr,
                demo?QFileDialog::DontUseNativeDialog:QFileDialog::Options{});
            if (!file.isEmpty()) attach->setText(tr("添付を外す  %1").arg(QFileInfo(file).fileName()));
        });
        auto *buttons = new QDialogButtonBox(&dialog);
        auto *save = buttons->addButton(tr("草稿を保存"), QDialogButtonBox::AcceptRole);
        save->setObjectName("draftSave");
        auto *cancel=buttons->addButton(tr("キャンセル"), QDialogButtonBox::RejectRole);
        cancel->setObjectName("draftCancel");
        auto *reconfirm=buttons->addButton(tr("保存先を再確認"),QDialogButtonBox::ActionRole);
        reconfirm->setObjectName("draftReconfirm");
        auto *confirmResult=buttons->addButton(tr("保存結果を確認"),QDialogButtonBox::ActionRole);
        confirmResult->setObjectName("draftConfirmResult");
        confirmResult->setEnabled(false);
        form->addRow(buttons);
        fs::path result;
        gg::DraftReceipt receipt;
        enum class DraftUiState { Editing, Reconfirm, Preparation, Uncertain, Unavailable };
        auto state=DraftUiState::Editing;
        bool changedEditingTarget=false;
        auto setState=[&](DraftUiState next) {
            state=next;
            const bool frozen=state==DraftUiState::Uncertain||state==DraftUiState::Unavailable;
            inputGuard.setFrozen(frozen);
            // Read-only keeps selection/copy available while preserving exactly
            // the five inputs associated with the original save operation.
            for(auto* edit:{from,to,subject})edit->setReadOnly(frozen);
            body->setReadOnly(frozen);
            attach->setEnabled(!frozen);
            save->setEnabled(state==DraftUiState::Editing);
            reconfirm->setEnabled(!frozen);
            confirmResult->setEnabled(state==DraftUiState::Uncertain&&bool(receipt));
        };
        auto syncOwnedReference=[&] {
            // The receipt only exports the original selection and entities
            // this operation itself created. An arbitrary fresh path is never
            // adopted to repair the list after failure or cancellation.
            try {
                if(changedEditingTarget)return;
                const auto verified=selected->draftReference(receipt);
                if(!verified)return;
                selections.at(account)=*verified;
                editingTarget=*verified;
                if(selectedAccount&&selectedAccount->account==account){selectedAccount=selected;selectedReference=*verified;}
            }catch(const gg::registry::Error& error) {
                if(error.code==gg::registry::Code::Resource)ui.statusbar->showMessage(
                    tr("利用できるファイル数が不足しています。他の処理を閉じて再試行してください。"));
            }catch(...){}
        };
        connect(reconfirm,&QPushButton::clicked,&dialog,[&] {
            if(state==DraftUiState::Uncertain||state==DraftUiState::Unavailable)return;
            try {
                auto fresh=selected;
                if(receipt.preparationPending()) {
                    selected->recoverDraftPreparation(receipt);
                    syncOwnedReference();receipt={};setState(DraftUiState::Reconfirm);
                }else fresh=std::make_shared<gg::Account>(account,locator,
                        [this](const char* stage){if(operationCheckpoint)operationCheckpoint(stage);});
                gg::registry::require(fresh->writable(),gg::registry::Code::Reconfirm);
                const auto currentTarget=fresh->reference();
                const auto confirmation=currentTarget==editingTarget?
                    tr("現在の「%1 / 草稿」を保存先として確認しますか？ 入力内容を保持して、本人の保存操作を待ちます。").arg(accountLabel(account)):
                    tr("保存先の実体が変更されています。現在の「%1 / 草稿」を新しい保存先として確認しますか？ 入力内容を保持して、本人の保存操作を待ちます。").arg(accountLabel(account));
                QMessageBox confirmationBox(QMessageBox::Question,tr("保存先を再確認"),confirmation,
                    QMessageBox::Yes|QMessageBox::Cancel,&dialog);
                confirmationBox.setTextFormat(Qt::PlainText);confirmationBox.setDefaultButton(QMessageBox::Cancel);
                if(confirmationBox.exec()!=QMessageBox::Yes)return;
                changedEditingTarget=changedEditingTarget||!(currentTarget==editingTarget);
                selected=std::move(fresh);editingTarget=currentTarget;
                destination->setText(accountLabel(account)+" / "+tr("草稿"));
                setState(DraftUiState::Editing);
            }catch(const gg::registry::Error& error) {
                QMessageBox::warning(&dialog,tr("保存できません"),error.code==gg::registry::Code::Resource?
                    tr("利用できるファイル数が不足しています。他の処理を閉じて再試行してください。"):
                    tr("保存先を確認できません。入力内容を保持しています。対象を復旧してから再確認してください。"));
            }catch(...) {
                QMessageBox::warning(&dialog,tr("保存できません"),tr("保存先を確認できません。入力内容を保持しています。対象を復旧してから再確認してください。"));
            }
        });
        connect(confirmResult,&QPushButton::clicked,&dialog,[&] {
            try {
                auto confirmed=selected->confirmDraft(receipt);
                if(confirmed){result=*confirmed;dialog.accept();return;}
                receipt={};setState(DraftUiState::Editing);
                QMessageBox::information(&dialog,tr("保存結果を確認"),tr("未保存であることを確認しました。入力内容を確認し、保存ボタンを押してください。"));
            }catch(...) {
                setState(DraftUiState::Uncertain);
                QMessageBox::warning(&dialog,tr("保存結果を確認"),tr("保存結果をまだ確認できません。入力内容を保持しています。重複を防ぐため再保存を停止しています。"));
            }
        });
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        connect(save, &QPushButton::clicked, &dialog, [&] {
            mail::Message m;
            m.subject = subject->text().toStdString();
            m.from = from->text().trimmed().toStdString();
            m.to = to->text().trimmed().toStdString();
            m.body = body->toPlainText().toStdString();
            if (!file.isEmpty()) m.attachments.emplace_back(file.toStdString());
            try { result = selected->createDraft(m,&receipt); dialog.accept(); }
            catch(const gg::registry::Error& error) {
                syncOwnedReference();
                const bool uncertain=error.code==gg::registry::Code::Uncertain;
                const bool preparation=receipt.preparationPending();
                setState(preparation?DraftUiState::Preparation:
                    uncertain?(receipt?DraftUiState::Uncertain:DraftUiState::Unavailable):DraftUiState::Reconfirm);
                QMessageBox::warning(&dialog,tr("保存できません"),
                    preparation?
                        tr("保存先の準備中に失敗しました。草稿はまだ作成していません。入力内容を保持しています。「保存先を再確認」で同じ対象を確認して同期を完了してください。"):
                    uncertain&&receipt?
                        tr("保存結果を確認できません。入力内容を保持しています。「保存結果を確認」で同じ草稿を確認してください。再保存は停止しています。"):
                    uncertain?
                        tr("保存結果を確認する情報が不足しています。入力内容を読み取り専用で保持しています。重複を防ぐため保存と保存先変更を停止しています。取消で閉じることができます。"):
                        error.code==gg::registry::Code::Resource?
                        tr("利用できるファイル数が不足しています。他の処理を閉じて「保存先を再確認」を押してください。入力内容は保持しています。"):
                        tr("保存先が変更された可能性があります。入力内容を保持しています。「保存先を再確認」で現在の対象を確認してから保存してください。"));
            }
            catch (...) {
                syncOwnedReference();
                if(receipt.preparationPending()) {
                    setState(DraftUiState::Preparation);
                    QMessageBox::warning(&dialog,tr("保存できません"),tr("保存先の準備中に失敗しました。草稿はまだ作成していません。入力内容を保持しています。「保存先を再確認」で同じ対象を確認して同期を完了してください。"));
                }else if(receipt){
                    setState(DraftUiState::Uncertain);
                    QMessageBox::warning(&dialog,tr("保存できません"),tr("保存結果を確認できません。入力内容を保持しています。「保存結果を確認」で同じ草稿を確認してください。再保存は停止しています。"));
                }else QMessageBox::warning(&dialog, tr("保存できません"),
                    tr("アドレス、本文（1 MiBまで）、添付、フォルダの権限と空き容量を確認してください。"));
            }
        });
        const auto accepted=dialog.exec()==QDialog::Accepted;
        syncOwnedReference();
        if (accepted && !result.empty()) {
            ui.search->clear();
            try { refresh(account / "草稿", result); }
            catch (...) { load(nullptr); ui.statusbar->showMessage(tr("保存済みです。一覧を再読み込みしてください。")); }
        }
    }
public:
    explicit Window(const fs::path& data, bool sample,std::shared_ptr<gg::registry::StorageLocator> storage,
                    std::function<QDateTime()> clock)
        : root(data),locator(std::move(storage)),now(std::move(clock)),demo(sample) {
        ui.setupUi(this);
        setWindowTitle(QString("GG-Mail") + (demo ? "  /  " + tr("デモ・終了時に破棄") :
                       locator->format2() ? QString() : "  /  " + tr("読み取り専用")));
        fileMenu = menuBar()->addMenu(tr("ファイル"));
        compose = fileMenu->addAction(tr("新規草稿"));
        compose->setShortcut(QKeySequence::New);
        connect(compose, &QAction::triggered, this, &Window::newDraft);
        auto *quit = fileMenu->addAction(tr("終了"));
        quit->setShortcut(QKeySequence::Quit);
        connect(quit, &QAction::triggered, this, &QWidget::close);
        auto *view = menuBar()->addMenu(tr("表示"));
        auto *refreshAction = view->addAction(tr("再読み込み"));
        refreshAction->setObjectName("reloadAction");
        refreshAction->setShortcut(QKeySequence(Qt::Key_F5));
        connect(refreshAction, &QAction::triggered, this, &Window::reload);
        auto *find = view->addAction(tr("検索"));
        find->setShortcut(QKeySequence::Find);
        connect(find, &QAction::triggered, this, [this] { ui.search->setFocus(); });
        setupFilters();
        auto* settings=menuBar()->addMenu(tr("設定"));
        auto* history=settings->addAction(tr("保存先と履歴"));
        history->setObjectName("storageHistory");
        connect(history,&QAction::triggered,this,[this]{
            gg::storageHistory(this,locator,selectedAccount);
            reload();
        });
        auto *about = menuBar()->addMenu(tr("ヘルプ"))->addAction(tr("このアプリについて"));
        connect(about, &QAction::triggered, this, [this]{
            QMessageBox::information(this, QApplication::applicationName() + QLatin1Char(' ') + QApplication::applicationVersion(),
                tr("閲覧・草稿保存・振り分け・ルール移行の試作版です。ネットワークでの送受信は行いません。"));
        });
        ui.compose->setText(compose->text());
        ui.reload->setText(refreshAction->text());
        ui.search->setPlaceholderText(tr("このフォルダの件名・差出人で検索"));
        ui.folders->setHeaderLabel(tr("フォルダ"));
        ui.messages->setColumnCount(3);
        ui.messages->setHorizontalHeaderLabels({tr("件名"), tr("差出人"), tr("日時")});
        ui.messages->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        ui.messages->setColumnWidth(1, 175);
        ui.messages->setColumnWidth(2, 165);
        ui.body->setPlaceholderText(tr("メールを選択すると本文が表示されます。"));
        ui.horizontal->setSizes({240,790});
        ui.vertical->setSizes({250,320});
        connect(ui.compose, &QPushButton::clicked, compose, &QAction::trigger);
        connect(ui.reload, &QPushButton::clicked, this, &Window::reload);
        ui.folders->installEventFilter(this);ui.folders->viewport()->installEventFilter(this);
        connect(ui.folders, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
            if(selectionState==SelectionState::AwaitSelection&&!selectionInput){
                QSignalBlocker blocker(ui.folders);ui.folders->clearSelection();ui.folders->setCurrentItem(nullptr);load(nullptr);return;
            }
            load(item,{},selectionInput);
        });
        connect(ui.search, &QLineEdit::textChanged, this, [this] { rows(); });
        connect(ui.messages, &QTableWidget::currentCellChanged, this, [this](int row) { preview(row); });
        if(sample) {
            mail::makeFolder(root/"Local"/"受信"/"Billing");
            sampleArrival(false,false);
        }
        refresh(sample ? root / "Local" / "草稿" : fs::path{});
        if(!sample&&mail::managed(root))
            ui.statusbar->showMessage(tr("旧形式は読み取り専用です。設定から別の保存先へ移行してください。"));
    }
    bool selectByInput(const fs::path& path,bool keyboard=false) {
        QPersistentModelIndex target;
        for(QTreeWidgetItemIterator walk(ui.folders);*walk;++walk){
            const auto data=(*walk)->data(0,Qt::UserRole);
            if(!data.isValid())continue;
            bool valid=false;
            const int index=data.toInt(&valid);
            if(!valid||index<0||std::size_t(index)>=directories.size())return false;
            if(directories.at(index).path==path){target=ui.folders->indexFromItem(*walk);break;}
        }
        if(!target.isValid())return false;
        ui.folders->scrollToItem(ui.folders->itemFromIndex(target));ui.folders->setFocus();
        if(!target.isValid())return false;
        if(keyboard){
            auto key=[&](int code){QKeyEvent press(QEvent::KeyPress,code,Qt::NoModifier);QApplication::sendEvent(ui.folders,&press);};
            key(Qt::Key_Home);
            for(std::size_t n=0;target.isValid()&&!(target==ui.folders->currentIndex())&&n<directories.size()+selections.size()+1;++n)key(Qt::Key_Down);
        }else{
            const QPoint pos=ui.folders->visualItemRect(ui.folders->itemFromIndex(target)).center();
            QMouseEvent press(QEvent::MouseButtonPress,QPointF(pos),QPointF(ui.folders->viewport()->mapToGlobal(pos)),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease,QPointF(pos),QPointF(ui.folders->viewport()->mapToGlobal(pos)),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
            QApplication::sendEvent(ui.folders->viewport(),&press);QApplication::sendEvent(ui.folders->viewport(),&release);
        }
        QApplication::processEvents();
        return target.isValid()&&target==ui.folders->currentIndex()&&folder>=0&&selectedAccount&&
            std::size_t(folder)<directories.size()&&directories.at(folder).path==path;
    }
    void pressReload(bool key) {
        if(key){
            activateWindow();setFocus();QApplication::processEvents();
            auto* action=findChild<QAction*>("reloadAction");bool triggered=false;
            const auto connection=connect(action,&QAction::triggered,this,[&]{triggered=true;});
            QKeyEvent event(QEvent::KeyPress,Qt::Key_F5,Qt::NoModifier);QApplication::sendEvent(this,&event);
            disconnect(connection);mail::ensure(triggered);
        }else ui.reload->click();
        QApplication::processEvents();
    }
    bool blockedActions() {
        filters->aboutToShow();
        if(folder>=0||selectedAccount||ui.folders->currentItem()||!ui.folders->selectedItems().isEmpty()||
            compose->isEnabled()||ui.compose->isEnabled())return false;
        for(auto* action:filters->actions())if(!action->isSeparator()&&action->isEnabled())return false;
        QKeyEvent newKey(QEvent::KeyPress,Qt::Key_N,Qt::ControlModifier);QApplication::sendEvent(this,&newKey);
        compose->trigger();
        for(auto* action:filters->actions())if(!action->isSeparator())action->trigger();
        return !QApplication::activeModalWidget();
    }
    bool automaticSelectionBlocked() {
        // Acquire both items after the final reload. A null child would make
        // setCurrentItem(nullptr) a no-op and skip the signal under test.
        auto* parent=ui.folders->topLevelItem(0);
        if(!parent||ui.folders->currentItem())return false;
        auto* child=parent->child(0);
        if(!child||!child->data(0,Qt::UserRole).isValid())return false;
        ui.folders->setCurrentItem(child);
        return blockedActions();
    }

    bool g8(const QString& lang){
        for(int kind=0;kind<3;kind++)for(bool draft:{false,true}){
            auto data=root.parent_path()/("g8-"+std::to_string(kind)+std::to_string(draft))/"mail";
            mail::makeFolder(data.parent_path());gg::migration2::create(data,data.parent_path()/"config/gg-mail-v2");
            auto l=std::make_shared<gg::registry::StorageLocator>(data,data.parent_path()/"config/gg-mail-v2");
            gg::Account a(data/"Local",l);a.save(a.book());
            Window w(data,true,l,now);w.show();QApplication::processEvents();
            if(!w.selectByInput(data/"Local/受信")||w.ui.messages->rowCount()!=1||!w.compose->isEnabled())return false;
            auto path=kind==0?a.base:kind==1?data/"Local/草稿":data/"Local";
            fs::rename(path,data.parent_path()/"retained");mail::makeFolder(path);
            const auto status=w.ui.statusbar->currentMessage();
            int dialogs=0;QTimer t;connect(&t,&QTimer::timeout,&w,[&]{
                if(auto* q=qobject_cast<QDialog*>(QApplication::activeModalWidget())){dialogs++;q->reject();}
            });t.start(0);
            auto* manage=w.findChild<QAction*>("manageRules");
            if(!manage)return false;
            if(draft)w.ui.compose->click();else manage->trigger();
            t.stop();
            if(status==w.ui.statusbar->currentMessage()||!w.blockedActions()||!fs::is_empty(path))return false;
            w.activateWindow();QApplication::processEvents();w.pressReload(false);w.pressReload(true);
            if(!w.blockedActions()||!fs::is_empty(path))return false;
            fs::rename(path,data.parent_path()/"foreign");fs::rename(data.parent_path()/"retained",path);
            w.pressReload(true);
            if(!w.blockedActions()||!w.automaticSelectionBlocked())return false;
            std::cout<<"G8 lang="<<lang.toStdString()<<" target="<<kind<<" draft="<<draft<<" dialogs="<<dialogs<<" notified="<<(status!=w.ui.statusbar->currentMessage())<<" compose="<<w.compose->isEnabled()<<" inbox="<<w.ui.messages->rowCount()<<" foreignEmpty="<<fs::is_empty(data.parent_path()/"foreign")<<std::endl;
            if(!w.selectByInput(data/"Local/受信",draft)||!w.compose->isEnabled()||w.batch.errors||
               w.ui.messages->rowCount()!=1||!fs::is_empty(data.parent_path()/"foreign"))return false;
        }
        return true;
    }
    bool check(const QString& code) {
        const QString menu = code == "zh" ? "文件" : code == "en" ? "File" : "ファイル";
        const QString subject = code == "zh" ? "主题" : code == "en" ? "Subject" : "件名";
        if(filters->title()!=(code=="zh"?"筛选":code=="en"?"Filters":"振り分け"))return false;
        if (fileMenu->title() != menu || ui.messages->horizontalHeaderItem(0)->text() != subject
            || !compose->isEnabled() || ui.messages->rowCount() != 1
            || !ui.body->toPlainText().contains("日本語 / English / 中文")) return false;
        ui.search->setText("ZZZ-NOT-FOUND");
        if (ui.messages->rowCount() || !ui.body->toPlainText().isEmpty()) return false;
        ui.search->clear();if(ui.messages->rowCount()!=1)return false;
        const auto held=root.parent_path()/"selected-review-held";
        const auto attachment=root.parent_path()/"synthetic-attachment.txt";
        {QFile f(display(attachment));if(!f.open(QIODevice::WriteOnly)||f.write("Synthetic attachment")!=20)return false;}
        auto fill=[&](QDialog* d)->bool {
            auto* from=d->findChild<QLineEdit*>("draftFrom");auto* to=d->findChild<QLineEdit*>("draftTo");
            auto* title=d->findChild<QLineEdit*>("draftSubject");auto* body=d->findChild<QPlainTextEdit*>("draftBody");
            auto* attach=d->findChild<QPushButton*>("draftAttachment");
            if(!from||!to||!title||!body||!attach)return false;
            from->setText("sender@example.invalid");to->setText("recipient@example.invalid");
            title->setText("Retained synthetic input");body->setPlainText("Keep all input");
            QTimer::singleShot(0,d,[&]{auto* chooser=qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
                if(chooser){chooser->selectFile(display(attachment));QMetaObject::invokeMethod(chooser,"accept");}});
            attach->click();
            return attach->text().contains("synthetic-attachment.txt");
        };
        auto retained=[&](QDialog* d){return d->findChild<QLineEdit*>("draftFrom")->text()=="sender@example.invalid"&&
            d->findChild<QLineEdit*>("draftTo")->text()=="recipient@example.invalid"&&
            d->findChild<QLineEdit*>("draftSubject")->text()=="Retained synthetic input"&&
            d->findChild<QPlainTextEdit*>("draftBody")->toPlainText()=="Keep all input"&&
            d->findChild<QPushButton*>("draftAttachment")->text().contains("synthetic-attachment.txt");};
        auto frozenInputs=[&](QDialog* d) {
            bool selectable=true;
            for(const auto* name:{"draftFrom","draftTo","draftSubject"}) {
                auto* edit=d->findChild<QLineEdit*>(name);
                if(!edit||!edit->isReadOnly()||!edit->isEnabled())return false;
                edit->setFocus();
                QKeyEvent select(QEvent::KeyPress,Qt::Key_A,Qt::ControlModifier);
                QApplication::sendEvent(edit,&select);selectable=selectable&&edit->hasSelectedText();
                QKeyEvent key(QEvent::KeyPress,Qt::Key_X,Qt::NoModifier,"X");QApplication::sendEvent(edit,&key);
                // Multicharacter text insertion without touching the real
                // clipboard exercises the same editor insertion boundary.
                QInputMethodEvent insertion;insertion.setCommitString("Synthetic pasted input");
                QApplication::sendEvent(edit,&insertion);
            }
            auto* edit=d->findChild<QPlainTextEdit*>("draftBody");
            if(!edit||!edit->isReadOnly()||!edit->isEnabled())return false;
            edit->setFocus();QKeyEvent select(QEvent::KeyPress,Qt::Key_A,Qt::ControlModifier);QApplication::sendEvent(edit,&select);
            selectable=selectable&&edit->textCursor().hasSelection();
            QKeyEvent key(QEvent::KeyPress,Qt::Key_X,Qt::NoModifier,"X");QApplication::sendEvent(edit,&key);
            QInputMethodEvent insertion;insertion.setCommitString("Synthetic pasted input");QApplication::sendEvent(edit,&insertion);
            auto* attach=d->findChild<QPushButton*>("draftAttachment");
            if(attach->isEnabled())return false;
            attach->click();
            return selectable&&retained(d)&&!QApplication::activeModalWidget()->inherits("QFileDialog");
        };
        auto replace=[&]{fs::rename(root/"Local",held);mail::makeFolder(root/"Local");
            for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(root/"Local"/name);};
        auto restore=[&]{fs::remove_all(root/"Local");fs::rename(held,root/"Local");};
        for(bool doSave:{false,true}){
            bool ok=false;
            QTimer::singleShot(0,this,[&] {
                auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!d)return;
                if(!fill(d)){d->reject();return;}
                replace();
                auto* save=d->findChild<QPushButton*>("draftSave");auto* reconfirm=d->findChild<QPushButton*>("draftReconfirm");
                QTimer::singleShot(0,d,[]{if(auto* warning=qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))warning->accept();});
                save->click();
                if(!retained(d)||save->isEnabled()||!reconfirm->isEnabled()){d->reject();return;}
                QTimer::singleShot(0,d,[]{if(auto* question=qobject_cast<QMessageBox*>(QApplication::activeModalWidget())){if(auto* yes=question->button(QMessageBox::Yes))yes->click();else question->accept();}});
                reconfirm->click();
                if(!retained(d)||save->isEnabled()||!mail::children(root/"Local/草稿",false).empty()){d->reject();return;}
                fs::rename(root/"Local",root.parent_path()/"displaced");
                fs::rename(held,root/"Local");
                QTimer::singleShot(0,d,[]{if(auto* box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget())){
                    if(auto* yes=box->button(QMessageBox::Yes))yes->click();else box->accept();}});
                reconfirm->click();
                ok=retained(d)&&save->isEnabled()&&mail::children(root/"Local/草稿",false).size()==1&&mail::children(root.parent_path()/"displaced/草稿",false).empty();
                if(doSave&&ok)save->click();else d->findChild<QPushButton*>("draftCancel")->click();
            });
            compose->trigger();
            if(!ok||mail::children(root/"Local/草稿",false).size()!=(doSave?2u:1u))return false;
            if(doSave){
                int saved=0;
                for(auto path:mail::children(root/"Local/草稿",false)){
                    const auto msg=mail::readDraft(path);
                    saved+=msg.from=="sender@example.invalid"&&msg.to=="recipient@example.invalid"&&msg.body=="Keep all input"&&msg.attachments.size()==1;
                }
                if(saved!=1)return false;
            }
            fs::rename(root/"Local",held);
            fs::rename(root.parent_path()/"displaced",root/"Local");
            // Button, F5 and mixed repeated refreshes must all retain the wait.
            for(bool key:{false,false,true,true,false,true}){pressReload(key);if(!blockedActions())return false;}
            restore();for(bool key:{true,false}){pressReload(key);if(!blockedActions())return false;}
            fs::rename(root/"Local",held);pressReload(false);pressReload(true);
            if(!directories.empty()||!blockedActions())return false;
            fs::rename(held,root/"Local");pressReload(false);if(!blockedActions())return false;
            struct stat rootMode{};if(::stat(root.c_str(),&rootMode)||::chmod(root.c_str(),0775))return false;
            pressReload(false);const bool failedBlocked=blockedActions();
            if(::chmod(root.c_str(),rootMode.st_mode&07777)||!failedBlocked)return false;
            pressReload(true);if(!blockedActions())return false;
            // Qt/programmatic selection changes are not a user's confirmation.
            if(!automaticSelectionBlocked())return false;
            if(!selectByInput(root/"Local/草稿",doSave)||!compose->isEnabled())return false;
            const auto reference=selectedAccount->reference();pressReload(false);pressReload(true);
            if(!selectedAccount||!(selectedAccount->reference()==reference)||!compose->isEnabled())return false;
        }
        for(bool cancelUnknown:{true,false}){
            bool uncertainRetained=false,confirmed=false,once=false;
            const auto beforeFiles=mail::children(root/"Local/草稿",false);
            operationCheckpoint=[&](const char* stage){if(std::string_view(stage)=="after-rename"&&!once){once=true;throw std::runtime_error("synthetic sync boundary");}};
            QTimer::singleShot(0,this,[&] {
                auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!d)return;
                if(!fill(d)){d->reject();return;}
                auto* save=d->findChild<QPushButton*>("draftSave");auto* result=d->findChild<QPushButton*>("draftConfirmResult");
                auto* reconfirm=d->findChild<QPushButton*>("draftReconfirm");
                QTimer::singleShot(0,d,[]{if(auto* warning=qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))warning->accept();});
                save->click();
                uncertainRetained=frozenInputs(d)&&!save->isEnabled()&&!reconfirm->isEnabled()&&result->isEnabled()&&mail::children(root/"Local/草稿",false).size()==beforeFiles.size()+1;
                if(!uncertainRetained){d->reject();return;}
                if(cancelUnknown){
                    const auto files=mail::children(root/"Local/草稿",false);
                    const auto newest=std::find_if(files.begin(),files.end(),[&](const auto& file){return std::find(beforeFiles.begin(),beforeFiles.end(),file)==beforeFiles.end();});
                    if(newest==files.end()){d->reject();return;}
                    const auto original=*newest,heldResult=root.parent_path()/"uncertain-result-held.eml";
                    fs::rename(original,heldResult);
                    confirmed=true;
                    for(int retry=0;retry<2;++retry) {
                        QTimer::singleShot(0,d,[]{if(auto* warning=qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))warning->accept();});
                        result->click();
                        confirmed=confirmed&&frozenInputs(d)&&!save->isEnabled()&&!reconfirm->isEnabled()&&result->isEnabled();
                    }
                    d->findChild<QPushButton*>("draftCancel")->click();
                    fs::rename(heldResult,original);
                }else {
                    QTimer::singleShot(0,d,[]{if(auto* warning=qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))warning->accept();});
                    result->click();confirmed=d->result()==QDialog::Accepted;
                    if(!confirmed)d->findChild<QPushButton*>("draftCancel")->click();
                }
            });
            compose->trigger();operationCheckpoint={};
            if(!uncertainRetained||!confirmed||mail::children(root/"Local/草稿",false).size()!=beforeFiles.size()+1)return false;
            const auto files=mail::children(root/"Local/草稿",false);
            const auto newest=std::find_if(files.begin(),files.end(),[&](const auto& file){return std::find(beforeFiles.begin(),beforeFiles.end(),file)==beforeFiles.end();});
            if(newest==files.end())return false;
            const auto original=mail::readDraft(*newest);
            if(original.subject!="Retained synthetic input"||original.body!="Keep all input"||original.attachments.size()!=1)return false;
        }
        std::cout<<"UI recovery locale="<<code.toStdString()<<" repeatedReload=13x2 explicitSelection=mouse+keyboard retained=5fields cancelAdded=0 retryAdded=1 uncertainConfirmed=1 uncertainUnavailable=blocked+cancel frozen=4editors+attachment keyAndTextInsertion=blocked copySelection=available\n";
        return mail::children(root/"Local/草稿",false).size()==4&&ui.messages->rowCount()==4&&
            language("fr-FR")=="ja"&&language("zh-Hans-CN")=="zh"&&language("en_US")=="en"&&g8(code)&&checkReview03(code)&&
            checkReview04Rules(code)&&checkReview04Drafts(code);
    }

    bool checkReview04Rules(const QString& code) {
        auto tree=[](const fs::path& path) {
            std::map<std::string,std::string> result;
            if(fs::exists(path))for(const auto& entry:fs::recursive_directory_iterator(path))
                result[entry.path().lexically_relative(path).native()]=entry.is_directory()?"directory":
                    mail::draft_detail::readFile(entry.path(),128*1024*1024);
            return result;
        };
        auto cancel=[](QDialog* dialog) {
            for(auto* box:dialog->findChildren<QDialogButtonBox*>())for(auto* button:box->buttons())
                if(box->buttonRole(button)==QDialogButtonBox::RejectRole){button->click();return true;}
            dialog->reject();return false;
        };
        for(const auto* scenario:{"normal","external","exchange","internal-failure","folder-cancel","owned-exchange"}) {
            const auto data=root.parent_path()/(std::string("review04-rules-")+scenario)/"mail";
            mail::makeFolder(data.parent_path());gg::migration2::create(data,data.parent_path()/"config/gg-mail-v2");
            auto storage=std::make_shared<gg::registry::StorageLocator>(data,data.parent_path()/"config/gg-mail-v2");
            if(std::string_view(scenario)=="exchange"){gg::Account setup(data/"Local",storage);setup.save(setup.book());}
            auto probe=std::make_unique<Window>(data,true,storage,now);probe->show();QApplication::processEvents();
            if(!probe->selectByInput(data/"Local/受信")||probe->ui.messages->rowCount()!=1)return false;
            const auto base=probe->selectedAccount->base;
            const bool external=std::string_view(scenario)=="external"||std::string_view(scenario)=="exchange"||std::string_view(scenario)=="owned-exchange";
            const bool internal=std::string_view(scenario)=="internal-failure"||std::string_view(scenario)=="owned-exchange";
            bool injected=false,folderCreated=false,timerFailed=false;std::map<std::string,std::string> foreign;
            auto exchange=[&] {
                if(fs::exists(base))fs::rename(base,base.parent_path()/"held-base");
                fs::create_directories(base);QFile marker(display(base/"marker.txt"));
                mail::ensure(marker.open(QIODevice::WriteOnly)&&marker.write("Synthetic marker")==16);marker.close();foreign=tree(base);
            };
            if(internal)probe->operationCheckpoint=[&](const char* stage) {
                if(injected||std::string_view(stage)!="after-lock")return;
                injected=true;if(external)exchange();throw gg::registry::Error(gg::registry::Code::Io);
            };
            const int rounds=std::string_view(scenario)=="normal"?2:1;
            for(int round=0;round<rounds;++round) {
                bool dialogSeen=false;int warnings=0;
                QTimer warningsTimer;
                connect(&warningsTimer,&QTimer::timeout,probe.get(),[&] {
                    if(auto* warning=qobject_cast<QMessageBox*>(QApplication::activeModalWidget())){++warnings;warning->accept();}
                });
                warningsTimer.start(0);
                QTimer::singleShot(0,&warningsTimer,[&] {
                    QPointer<QDialog> dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
                    if(!dialog||dialog->objectName()!="ruleManager"){timerFailed=true;if(dialog)dialog->reject();return;}
                    dialogSeen=true;
                    try {
                        if(external&&!internal){exchange();injected=true;}
                        if(std::string_view(scenario)=="folder-cancel") {
                            auto* add=dialog->findChild<QPushButton*>("addRule");
                            if(!add||!add->isEnabled()){timerFailed=true;dialog->reject();return;}
                            QTimer::singleShot(0,&warningsTimer,[&] {
                                QPointer<QDialog> editor=qobject_cast<QDialog*>(QApplication::activeModalWidget());
                                if(!editor||editor->objectName()!="ruleEditor"){timerFailed=true;if(editor)editor->reject();return;}
                                try {
                                    auto* action=editor->findChild<QComboBox*>("actionType");
                                    if(!action||action->findData("move")<0){timerFailed=true;editor->reject();return;}
                                    action->setCurrentIndex(action->findData("move"));
                                    auto* folders=editor->findChild<QComboBox*>("actionValue");
                                    if(!folders||folders->findData("受信")<0){timerFailed=true;editor->reject();return;}
                                    folders->setCurrentIndex(folders->findData("受信"));
                                    auto* create=editor->findChild<QPushButton*>("newFolder");
                                    if(!create||!create->isEnabled()){timerFailed=true;editor->reject();return;}
                                    QTimer::singleShot(0,&warningsTimer,[&] {
                                        QPointer<QDialog> active=qobject_cast<QDialog*>(QApplication::activeModalWidget());
                                        try{
                                            if(auto* name=qobject_cast<QInputDialog*>(active.data())){
                                                name->setTextValue("CreatedThenCancelled");
                                                for(auto* box:name->findChildren<QDialogButtonBox*>()){
                                                    auto* ok=box->button(QDialogButtonBox::Ok);
                                                    if(ok&&ok->isEnabled()){ok->click();return;}
                                                }
                                            }
                                        }catch(...){timerFailed=true;}
                                        timerFailed=true;if(active)active->reject();
                                    });
                                    create->click();
                                    if(timerFailed||!editor||!probe->selectedAccount){timerFailed=true;if(editor)editor->reject();return;}
                                    folderCreated=probe->selectedAccount->folders().contains("受信/CreatedThenCancelled");
                                    if(!cancel(editor))timerFailed=true;
                                }catch(...){timerFailed=true;if(editor)editor->reject();}
                            });
                            add->click();
                            if(timerFailed||!dialog){timerFailed=true;if(dialog)dialog->reject();return;}
                            if(!cancel(dialog))timerFailed=true;
                        }else{
                            auto* save=dialog->findChild<QPushButton*>("saveRules");
                            if(!save||!save->isEnabled()){timerFailed=true;dialog->reject();return;}
                            save->click();
                        }
                    }catch(...){timerFailed=true;if(dialog)dialog->reject();}
                });
                auto* manage=probe->findChild<QAction*>("manageRules");
                if(!manage||!manage->isEnabled())return false;
                manage->trigger();warningsTimer.stop();
                if(timerFailed||!dialogSeen)return false;
                const bool selected=probe->folder>=0&&probe->directories.at(probe->folder).path==data/"Local/受信";
                const bool preserved=external&&tree(base)==foreign;
                if(external) {
                    if(!injected||!preserved||selected||probe->compose->isEnabled()||!probe->blockedActions())return false;
                    probe->pressReload(false);probe->pressReload(true);if(!probe->blockedActions())return false;
                    if(probe->ui.folders->topLevelItemCount()!=0||!probe->directories.empty())return false;
                    if(!probe->blockedActions()||probe->selectByInput(data/"Local/受信",true)||
                       !probe->blockedActions()||tree(base)!=foreign)return false;
                    const auto retained=base.parent_path()/"retained-foreign";
                    fs::rename(base,retained);
                    fs::rename(base.parent_path()/"held-base",base);probe->pressReload(true);
                    if(!probe->blockedActions()||!probe->automaticSelectionBlocked())return false;
                    if(!probe->selectByInput(data/"Local/受信",true)||probe->ui.messages->rowCount()!=1||
                       !probe->selectedAccount||probe->selectedAccount->base!=base||probe->batch.errors||
                       !probe->compose->isEnabled()||!probe->ui.compose->isEnabled()||
                       probe->ui.body->toPlainText().isEmpty()||tree(retained)!=foreign)return false;
                    probe->filters->aboutToShow();
                    if(!manage->isEnabled())return false;
                }else {
                    if(!selected||!probe->selectedAccount||probe->ui.messages->rowCount()!=1||probe->batch.errors||probe->ui.body->toPlainText().isEmpty()||!probe->compose->isEnabled())return false;
                    if(probe->ui.statusbar->currentMessage()==tr("選択していた保存先が変更されました。一覧で保存先を選び直してください。"))return false;
                    if(std::string_view(scenario)=="normal"&&(warnings||probe->selectedAccount->history().isEmpty()))return false;
                    if(internal&&(!injected||warnings!=1||!probe->selectedAccount->history().isEmpty()))return false;
                    if(std::string_view(scenario)=="folder-cancel"&&(!folderCreated||warnings||!probe->selectedAccount->history().isEmpty()))return false;
                }
                std::cout<<"REVIEW04 UI locale="<<code.toStdString()<<" rules="<<scenario<<" round="<<round+1<<" preserved-selection="<<(!external&&selected)
                    <<" inbox="<<probe->ui.messages->rowCount()<<" body="<<!probe->ui.body->toPlainText().isEmpty()<<" compose="<<probe->compose->isEnabled()
                    <<" warnings="<<warnings<<" foreignUnchanged="<<preserved<<" auto-return="<<(external?"blocked":"same-target")<<"\n";
            }
            probe->operationCheckpoint={};
        }
        return true;
    }

    bool checkReview03(const QString& code) {
        auto fixture=[&](const std::string& name) {
            const auto data=root.parent_path()/("review03-ui-"+name)/"MailData";
            mail::makeFolder(data.parent_path());
            gg::migration2::create(data,data.parent_path()/"config/gg-mail-v2");
            auto storage=std::make_shared<gg::registry::StorageLocator>(data,data.parent_path()/"config/gg-mail-v2");
            auto window=std::make_unique<Window>(data,true,std::move(storage),now);
            window->show();QApplication::processEvents();return window;
        };
        auto dismiss=[] {if(auto* warning=qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))warning->accept();};
        const auto attachment=root.parent_path()/"synthetic-attachment.txt";
        auto fill=[&](QDialog* dialog) {
            dialog->findChild<QLineEdit*>("draftFrom")->setText("sender@example.invalid");
            dialog->findChild<QLineEdit*>("draftTo")->setText("recipient@example.invalid");
            dialog->findChild<QLineEdit*>("draftSubject")->setText("Review03 synthetic subject");
            dialog->findChild<QPlainTextEdit*>("draftBody")->setPlainText("Review03 synthetic body");
            QTimer::singleShot(0,dialog,[&] {if(auto* chooser=qobject_cast<QFileDialog*>(QApplication::activeModalWidget())) {
                chooser->selectFile(display(attachment));QMetaObject::invokeMethod(chooser,"accept");}});
            dialog->findChild<QPushButton*>("draftAttachment")->click();
        };
        auto retained=[](QDialog* dialog) {return dialog->findChild<QLineEdit*>("draftFrom")->text()=="sender@example.invalid"&&
            dialog->findChild<QLineEdit*>("draftTo")->text()=="recipient@example.invalid"&&
            dialog->findChild<QLineEdit*>("draftSubject")->text()=="Review03 synthetic subject"&&
            dialog->findChild<QPlainTextEdit*>("draftBody")->toPlainText()=="Review03 synthetic body"&&
            dialog->findChild<QPushButton*>("draftAttachment")->text().contains("synthetic-attachment.txt");};
        auto emls=[](const fs::path& data) {return fs::exists(data/"Local/草稿")?mail::children(data/"Local/草稿",false).size():std::size_t(0);};
        for(const auto& scenario:{"invalid","internal","exchange"}) {
            auto probe=fixture(scenario);
            const auto base=probe->selectedAccount->base;
            if(!fs::exists(base)||emls(probe->root))return false;
            const auto baseTime=fs::last_write_time(base);
            bool fired=false,preserved=false;
            if(std::string_view(scenario)!="invalid")probe->operationCheckpoint=[&](const char* stage) {
                if(fired||std::string_view(stage)!="after-lock")return;
                fired=true;
                if(std::string_view(scenario)=="exchange") {
                    fs::rename(probe->root/"Local",probe->root.parent_path()/"original-local");mail::makeFolder(probe->root/"Local");
                    for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(probe->root/"Local"/name);
                }
                throw gg::registry::Error(gg::registry::Code::Io);
            };
            QTimer::singleShot(0,probe.get(),[&] {
                auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!d)return;
                fill(d);if(std::string_view(scenario)=="invalid")d->findChild<QLineEdit*>("draftTo")->setText("badaddress");
                QTimer::singleShot(0,d,dismiss);d->findChild<QPushButton*>("draftSave")->click();
                preserved=d->findChild<QLineEdit*>("draftSubject")->text()=="Review03 synthetic subject"&&
                    d->findChild<QPlainTextEdit*>("draftBody")->toPlainText()=="Review03 synthetic body";
                d->findChild<QPushButton*>("draftCancel")->click();
            });
            probe->compose->trigger();probe->operationCheckpoint={};
            if(!preserved||emls(probe->root))return false;
            const bool chosen=probe->selectByInput(probe->root/"Local/受信");
            if(std::string_view(scenario)=="exchange") {
                if(chosen||probe->compose->isEnabled())return false;
            }else if(!chosen||probe->ui.messages->rowCount()!=1||probe->batch.errors||!probe->compose->isEnabled()||
                (std::string_view(scenario)=="invalid"&&fs::last_write_time(base)!=baseTime))return false;
            std::cout<<"REVIEW03 UI locale="<<code.toStdString()<<" item=5 scenario="<<scenario<<" inbox="<<probe->ui.messages->rowCount()<<
                " errors="<<probe->batch.errors<<" compose="<<probe->compose->isEnabled()<<" added="<<emls(probe->root)<<" ownedBase="<<fs::exists(base)<<"\n";
        }
        for(bool key:{false,true}) {
            auto probe=fixture(key?"reload-key":"reload-button");
            const auto held=probe->root.parent_path()/"original-local";
            fs::rename(probe->root/"Local",held);mail::makeFolder(probe->root/"Local");
            for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(probe->root/"Local"/name);
            probe->pressReload(key);
            if(!probe->blockedActions()||probe->selectByInput(probe->root/"Local/受信",key))return false;
            fs::rename(probe->root/"Local",probe->root.parent_path()/"foreign");
            fs::rename(held,probe->root/"Local");probe->pressReload(key);
            if(!probe->blockedActions()||!probe->selectByInput(probe->root/"Local/受信",key)||
                probe->ui.messages->rowCount()!=1||probe->batch.errors||!probe->compose->isEnabled())return false;
            std::cout<<"REVIEW03 UI locale="<<code.toStdString()<<" item=7 reloads=1 input="<<(key?"key":"mouse")<<" inbox=1 errors=0 compose=1\n";
        }
        for(const auto* phase:{"base","draft"})for(const auto* action:{"retry","cancel","continued","exchange"}) {
            auto probe=fixture(std::string("prepare-")+phase+"-"+action);
            if(std::string_view(phase)=="draft") {
                probe->pressReload(false);
                if(!probe->selectByInput(probe->root/"Local/受信"))return false;
            }
            bool failed=false,controls=false,recovered=false,message=false;
            probe->operationCheckpoint=[&](const char* stage) {
                const bool target=std::string_view(phase)=="base"?
                    std::string_view(stage)=="before-preparation-sync"&&fs::exists(probe->selectedAccount->base):
                    std::string_view(stage)=="before-draft-directory-sync";
                if(target&&!failed){failed=true;throw gg::registry::Error(gg::registry::Code::Io);}
                if(std::string_view(action)=="continued"&&std::string_view(stage)=="before-preparation-resync")
                    throw gg::registry::Error(gg::registry::Code::Io);
            };
            QTimer::singleShot(0,probe.get(),[&] {
                auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!d)return;
                fill(d);
                QTimer::singleShot(0,d,[&] {if(auto* warning=qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                    message=warning->text()==tr("保存先の準備中に失敗しました。草稿はまだ作成していません。入力内容を保持しています。「保存先を再確認」で同じ対象を確認して同期を完了してください。");warning->accept();}});
                auto* save=d->findChild<QPushButton*>("draftSave");auto* reconfirm=d->findChild<QPushButton*>("draftReconfirm");
                auto* result=d->findChild<QPushButton*>("draftConfirmResult");
                save->click();
                controls=failed&&message&&retained(d)&&!save->isEnabled()&&reconfirm->isEnabled()&&!result->isEnabled()&&
                    !d->findChild<QLineEdit*>("draftSubject")->isReadOnly()&&d->findChild<QPushButton*>("draftAttachment")->isEnabled()&&!emls(probe->root);
                if(!controls){d->findChild<QPushButton*>("draftCancel")->click();return;}
                if(std::string_view(action)=="cancel"){recovered=true;d->findChild<QPushButton*>("draftCancel")->click();return;}
                if(std::string_view(action)=="exchange") {
                    fs::rename(probe->root/"Local",probe->root.parent_path()/"original-local");mail::makeFolder(probe->root/"Local");
                    for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(probe->root/"Local"/name);
                }
                QTimer::singleShot(0,d,[&] {if(auto* message=qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                    if(message->standardButtons().testFlag(QMessageBox::Yes))message->button(QMessageBox::Yes)->click();else message->accept();}});
                reconfirm->click();
                if(std::string_view(action)=="retry") {
                    recovered=retained(d)&&save->isEnabled()&&!result->isEnabled()&&!emls(probe->root);
                    if(recovered){QTimer::singleShot(0,d,dismiss);save->click();
                        recovered=d->result()==QDialog::Accepted;if(!recovered)d->findChild<QPushButton*>("draftCancel")->click();return;}
                }else recovered=retained(d)&&!save->isEnabled()&&reconfirm->isEnabled()&&!result->isEnabled()&&!emls(probe->root);
                d->findChild<QPushButton*>("draftCancel")->click();
            });
            probe->compose->trigger();probe->operationCheckpoint={};
            const auto expected=std::string_view(action)=="retry"?1u:0u;
            if(!controls||!recovered||emls(probe->root)!=expected)return false;
            if(std::string_view(action)=="cancel"&&(!probe->selectByInput(probe->root/"Local/受信")||
                probe->ui.messages->rowCount()!=1||probe->batch.errors||!probe->compose->isEnabled()))return false;
            std::cout<<"REVIEW03 UI locale="<<code.toStdString()<<" item=6 phase="<<phase<<" action="<<action<<
                " failedAdded=0 reconfirmAdded=0 finalAdded="<<emls(probe->root)<<" retained=5 controls=actionable\n";
        }
        for(const auto* scenario:{"precommit","post-sync","post-exchange"}) {
            auto probe=fixture(std::string("uncertain-")+scenario);
            bool injected=false,checked=false,frozen=false;
            const auto held=probe->root.parent_path()/"original-draft.eml";
            fs::path foreignFile;struct stat foreignIdentity{};std::string foreignContent;
            probe->operationCheckpoint=[&](const char* stage) {
                const std::string_view expected=std::string_view(scenario)=="precommit"?"before-rename":
                    std::string_view(scenario)=="post-sync"?"before-dir-sync":"after-rename";
                if(injected||std::string_view(stage)!=expected)return;
                injected=true;
                if(std::string_view(scenario)=="post-exchange") {
                    const auto files=mail::children(probe->root/"Local/草稿",false);
                    mail::ensure(files.size()==1);fs::rename(files.front(),held);fs::copy_file(held,files.front());
                    mail::ensure(!::chmod(files.front().c_str(),0600));
                    foreignFile=files.front();mail::ensure(!::stat(foreignFile.c_str(),&foreignIdentity));
                    foreignContent=mail::draft_detail::readFile(foreignFile,1024*1024);
                }
                throw gg::registry::Error(gg::registry::Code::Uncertain);
            };
            QTimer::singleShot(0,probe.get(),[&] {
                auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!d)return;fill(d);
                auto* save=d->findChild<QPushButton*>("draftSave");auto* reconfirm=d->findChild<QPushButton*>("draftReconfirm");
                auto* result=d->findChild<QPushButton*>("draftConfirmResult");
                QTimer::singleShot(0,d,dismiss);save->click();
                if(std::string_view(scenario)=="precommit") {
                    // The storage layer proves that publication never began.
                    // Its preparation recovery path remains editable and must
                    // not direct the user to an unavailable result check.
                    frozen=injected&&retained(d)&&!save->isEnabled()&&reconfirm->isEnabled()&&!result->isEnabled()&&
                        !d->findChild<QLineEdit*>("draftSubject")->isReadOnly()&&!d->findChild<QPlainTextEdit*>("draftBody")->isReadOnly()&&
                        d->findChild<QPushButton*>("draftAttachment")->isEnabled()&&!emls(probe->root);
                    if(!frozen){d->findChild<QPushButton*>("draftCancel")->click();return;}
                    QTimer::singleShot(0,d,[] {if(auto* question=qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
                        question->button(QMessageBox::Yes)->click();});
                    reconfirm->click();
                    checked=retained(d)&&save->isEnabled()&&!result->isEnabled()&&!emls(probe->root);
                    if(checked){probe->operationCheckpoint={};QTimer::singleShot(0,d,dismiss);save->click();
                        checked=d->result()==QDialog::Accepted;if(!checked)d->findChild<QPushButton*>("draftCancel")->click();return;}
                    d->findChild<QPushButton*>("draftCancel")->click();return;
                }
                frozen=injected&&retained(d)&&!save->isEnabled()&&!reconfirm->isEnabled()&&result->isEnabled()&&
                    d->findChild<QLineEdit*>("draftFrom")->isReadOnly()&&d->findChild<QLineEdit*>("draftTo")->isReadOnly()&&
                    d->findChild<QLineEdit*>("draftSubject")->isReadOnly()&&d->findChild<QPlainTextEdit*>("draftBody")->isReadOnly()&&
                    !d->findChild<QPushButton*>("draftAttachment")->isEnabled();
                if(!frozen){d->findChild<QPushButton*>("draftCancel")->click();return;}
                QTimer::singleShot(0,d,dismiss);
                result->click();
                if(std::string_view(scenario)=="post-sync") {checked=d->result()==QDialog::Accepted;
                    if(!checked)d->findChild<QPushButton*>("draftCancel")->click();return;}
                else checked=retained(d)&&!save->isEnabled()&&!reconfirm->isEnabled()&&result->isEnabled()&&
                    d->findChild<QLineEdit*>("draftSubject")->isReadOnly()&&d->findChild<QPlainTextEdit*>("draftBody")->isReadOnly()&&fs::exists(held);
                d->findChild<QPushButton*>("draftCancel")->click();
            });
            probe->compose->trigger();probe->operationCheckpoint={};
            if(!frozen||!checked||emls(probe->root)!=1)return false;
            if(std::string_view(scenario)=="post-exchange") {
                struct stat current{};
                if(::stat(foreignFile.c_str(),&current)||current.st_dev!=foreignIdentity.st_dev||current.st_ino!=foreignIdentity.st_ino||
                    mail::draft_detail::readFile(foreignFile,1024*1024)!=foreignContent)return false;
            }
            std::cout<<"REVIEW03 UI locale="<<code.toStdString()<<" item="<<(std::string_view(scenario)=="post-exchange"?3:6)<<
                " scenario="<<scenario<<" finalAdded=1 duplicate=0 foreignDeleted=0 retained=5 result="<<
                (std::string_view(scenario)=="post-exchange"?"blocked+cancel":"confirmed")<<"\n";
        }
        return true;
    }

    bool checkReview04Drafts(const QString& code) {
        auto fixture=[&](const std::string& name) {
            const auto data=root.parent_path()/("review04-draft-ui-"+name)/"MailData";
            mail::makeFolder(data.parent_path());gg::migration2::create(data,data.parent_path()/"config/gg-mail-v2");
            auto storage=std::make_shared<gg::registry::StorageLocator>(data,data.parent_path()/"config/gg-mail-v2");
            auto window=std::make_unique<Window>(data,true,std::move(storage),now);
            window->show();QApplication::processEvents();return window;
        };
        auto dismiss=[] {if(auto* message=qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))message->accept();};
        auto fill=[](QDialog* dialog,const QString& body) {
            dialog->findChild<QLineEdit*>("draftFrom")->setText("sender@example.invalid");
            dialog->findChild<QLineEdit*>("draftTo")->setText("recipient@example.invalid");
            dialog->findChild<QLineEdit*>("draftSubject")->setText("Review04 draft preparation");
            dialog->findChild<QPlainTextEdit*>("draftBody")->setPlainText(body);
        };
        auto emls=[](const fs::path& data) {
            if(!fs::exists(data/"Local/草稿"))return std::size_t(0);
            const auto files=mail::children(data/"Local/草稿",false);
            return std::size_t(std::count_if(files.begin(),files.end(),[](const auto& file){
                return file.extension()==".eml"&&file.filename().native().starts_with("draft-");}));
        };
        for(bool legacy:{false,true})for(bool exchange:{false,true}){
            auto probe=fixture(std::string(legacy?"legacy":"base")+(exchange?"-exchange":"-continue"));
            if(legacy){probe->pressReload(false);
                if(!probe->selectByInput(probe->root/"Local/受信"))return false;}
            bool fault=true;int attempts=0;
            const auto boundary=legacy?"before-draft-directory-sync":"before-preparation-sync";
            probe->operationCheckpoint=[&](const char* stage){
                if(std::string_view(stage)==boundary){++attempts;if(fault)throw gg::registry::Error(gg::registry::Code::Io);}
            };
            auto failAndCancel=[&](const QString& body,bool replaceTarget) {
                bool cancelled=false,retained=false,actionable=false;int warnings=0;
                QTimer::singleShot(0,probe.get(),[&] {
                    auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!dialog)return;
                    fill(dialog,body);
                    if(replaceTarget){
                        const auto target=legacy?probe->root/"Local/草稿":probe->selectedAccount->base;
                        fs::rename(target,target.parent_path()/"retained-review04-preparation");mail::makeFolder(target);
                        std::ofstream marker(target/"foreign-marker",std::ios::binary);marker<<"Synthetic replacement";
                    }
                    QTimer::singleShot(0,dialog,[&]{if(auto* warning=qobject_cast<QMessageBox*>(QApplication::activeModalWidget())){
                        ++warnings;warning->accept();}});
                    auto* save=dialog->findChild<QPushButton*>("draftSave");save->click();
                    retained=dialog->findChild<QPlainTextEdit*>("draftBody")->toPlainText()==body&&
                        dialog->findChild<QLineEdit*>("draftSubject")->text()=="Review04 draft preparation";
                    actionable=!save->isEnabled()&&dialog->findChild<QPushButton*>("draftReconfirm")->isEnabled()&&
                        !dialog->findChild<QPushButton*>("draftConfirmResult")->isEnabled()&&
                        !dialog->findChild<QPlainTextEdit*>("draftBody")->isReadOnly();
                    dialog->findChild<QPushButton*>("draftCancel")->click();cancelled=dialog->result()==QDialog::Rejected;
                });
                probe->compose->trigger();
                return cancelled&&retained&&actionable&&warnings==1&&emls(probe->root)==0;
            };
            if(!failAndCancel("Cancelled first body",false)||attempts!=1)return false;
            if(!probe->selectByInput(probe->root/"Local/受信")||!probe->compose->isEnabled())return false;
            if(exchange){
                const auto baseBefore=probe->selectedAccount->base;
                if(!failAndCancel("Replacement must remain untouched",true)||attempts!=1||(probe->selectedAccount&&probe->selectedAccount->writable()))return false;
                const auto target=legacy?probe->root/"Local/草稿":baseBefore;
                std::ifstream marker(target/"foreign-marker",std::ios::binary);
                if(std::string(std::istreambuf_iterator<char>(marker),{})!="Synthetic replacement")return false;
                probe->operationCheckpoint={};
                std::cout<<"REVIEW04 UI locale="<<code.toStdString()<<" F4 parent="<<(legacy?"legacy":"accounts")<<
                    " scenario=exchange initial-failure=1 cancelled=1 external-write=0 final-eml=0 retained=2\n";
                continue;
            }
            if(!failAndCancel("Explicit second body",false)||attempts!=2)return false;
            if(!probe->selectByInput(probe->root/"Local/受信")||!probe->compose->isEnabled())return false;
            fault=false;bool accepted=false;
            QTimer::singleShot(0,probe.get(),[&] {
                auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!dialog)return;
                fill(dialog,"Explicit second body");QTimer::singleShot(0,dialog,dismiss);
                dialog->findChild<QPushButton*>("draftSave")->click();accepted=dialog->result()==QDialog::Accepted;
                if(!accepted)dialog->findChild<QPushButton*>("draftCancel")->click();
            });
            probe->compose->trigger();probe->operationCheckpoint={};
            if(!accepted||attempts!=3||emls(probe->root)!=1)return false;
            const auto saved=mail::children(probe->root/"Local/草稿",false);
            if(mail::readDraft(saved.front()).body!="Explicit second body")return false;
            std::cout<<"REVIEW04 UI locale="<<code.toStdString()<<" F4 parent="<<(legacy?"legacy":"accounts")<<
                " scenario=continued-cancel-recover first-attempts=1 second-attempts=1 continued-eml=0 recovered-eml=1 old-body=0\n";
        }
        return true;
    }

#ifdef GG_GENERATION_UI_TEST
    bool checkHistory(){
        bool held=false;
        QTimer t;connect(&t,&QTimer::timeout,this,[&]{
            auto* dlg=qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if(!dlg||dlg->objectName()!="historyDialog")return;
            auto* table=dlg->findChild<QTableWidget*>("historyTable");
            held=table&&table->rowCount()>0&&table->selectedItems().empty();
            QKeyEvent key(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
            QApplication::sendEvent(dlg,&key);
        });
        t.start(10);findChild<QAction*>("storageHistory")->trigger();t.stop();
        return held&&compose->isEnabled();
    }
    bool checkResources(int limit,rlim_t expectedHard) {
        int stage=0;
        try {
        auto countFd=[]()->int {DIR* d=::opendir("/proc/self/fd");if(!d)return -1;int n=0;
            while(const auto* item=::readdir(d))if(std::string_view(item->d_name)!="."&&std::string_view(item->d_name)!="..")++n;
            ::closedir(d);return n;};
        struct rlimit effective{};if(::getrlimit(RLIMIT_NOFILE,&effective)||effective.rlim_cur!=rlim_t(limit)||effective.rlim_max!=expectedHard)return false;
        stage=1;pressReload(false);
        if(selections.size()!=40||ui.folders->topLevelItemCount()!=40)return false;
        const auto normalCount=selections.size();
        auto snapshot=[](const fs::path& account){
            std::map<fs::path,std::string> result;
            for(const auto& entry:fs::recursive_directory_iterator(account)){
                if(entry.is_directory())result.emplace(entry.path().lexically_relative(account),"directory");
                else if(entry.is_regular_file())result.emplace(entry.path().lexically_relative(account),mail::draft_detail::readFile(entry.path(),1024*1024));
                else throw std::runtime_error("unexpected synthetic entry");
            }
            return result;
        };
        std::map<fs::path,std::map<fs::path,std::string>> metadata;
        std::map<fs::path,std::pair<gg::AccountReference,std::map<fs::path,std::string>>> untouched;
        for(const auto& [account,reference]:selections)if(account!=root/"Local"&&account!=root/"Mailbox9")untouched.emplace(account,std::make_pair(reference,snapshot(account)));
        for(const auto& [a,e]:untouched)metadata[a]=snapshot(e.first.storage.base);
        const auto source=root.parent_path()/"filter.txt";
        {QFile f(display(source));const QByteArray bytes="\xef\xbb\xbf" "Synthetic\r\n\t\"From:\" が \"sender@example.invalid\" である\r\n\t→ \"受信\"に移動する\r\n";
            if(!f.open(QIODevice::WriteOnly)||f.write(bytes)!=bytes.size())return false;}
        int maximum=countFd(),migrationCount=-1;
        auto observe=[&]{const int n=countFd();maximum=std::max(maximum,n);return n;};
        auto cancelMigration=[&](int expected=40){
            QTimer inspect;inspect.setInterval(0);bool shown=false;
            connect(&inspect,&QTimer::timeout,this,[&]{observe();auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget());
                auto* choices=d?d->findChild<QComboBox*>("targetAccount"):nullptr;
                if(!choices)return;
                migrationCount=choices->count()-1;std::set<QString> names;
                for(int n=1;n<choices->count();++n)names.insert(choices->itemText(n));
                shown=migrationCount==expected&&names.size()==std::size_t(expected);
                if(expected==39)shown=shown&&!names.contains("Local")&&!names.contains("retained");inspect.stop();d->reject();});
            inspect.start();gg::migrate(this,*selectedAccount,{"受信"},display(source));inspect.stop();return shown;
        };
        stage=2;if(!selectByInput(root/"Local/草稿")||!cancelMigration())return false;
        const int normalMigrationCount=migrationCount;
        // Warm up Qt's worker and dialog infrastructure before leak accounting.
        QTimer::singleShot(0,this,[&]{observe();if(auto*d=qobject_cast<QDialog*>(QApplication::activeModalWidget()))d->findChild<QPushButton*>("draftCancel")->click();});compose->trigger();
        stage=3;const int before=observe();int after=before;
        for(int n=0;n<10;++n){
            pressReload(n%2);if(selections.size()!=40)return false;
            const auto chosen=n%2?root/"Local/草稿":root/"Mailbox9/草稿";
            if(!selectByInput(chosen,n%2))return false;
            QTimer::singleShot(0,this,[&]{observe();if(auto*d=qobject_cast<QDialog*>(QApplication::activeModalWidget()))d->findChild<QPushButton*>("draftCancel")->click();});compose->trigger();
            if(!cancelMigration())return false;after=observe();if(after>before)return false;
        }
        stage=4;int saved=0;
        for(const auto& a:{root/"Local",root/"Mailbox9"}){
            if(!selectByInput(a/"草稿"))return false;
            QTimer::singleShot(0,this,[&]{observe();if(auto*d=qobject_cast<QDialog*>(QApplication::activeModalWidget())){
                d->findChild<QLineEdit*>("draftSubject")->setText("FD synthetic draft");d->findChild<QPlainTextEdit*>("draftBody")->setPlainText("FD readback");d->findChild<QPushButton*>("draftSave")->click();}});compose->trigger();
            const auto files=mail::children(a/"草稿",false);int matches=0;
            for(const auto& file:files)if(mail::readDraft(file).subject=="FD synthetic draft"&&mail::readDraft(file).body=="FD readback")++matches;
            if(matches!=1)return false;++saved;
        }
        stage=5;for(const auto& [account,expected]:untouched){
            gg::Account current(expected.first,locator);
            if(snapshot(account)!=expected.second||snapshot(current.base)!=metadata.at(account))return false;
        }
        // A value captured by the list cannot silently adopt a later entity.
        const auto other=root/"Mailbox39",held=root.parent_path()/"fd-held";
        fs::rename(other,held);mail::makeFolder(other);for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(other/name);
        if(selectByInput(other/"草稿")&&compose->isEnabled())return false;
        for(bool key:{true,true,false,false}){pressReload(key);if(!blockedActions())return false;}
        fs::remove_all(other);fs::rename(held,other);pressReload(false);if(!blockedActions())return false;
        if(!selectByInput(root/"Local/草稿"))return false;
        // R1 remains enforced after reducing the list's descriptor lifetime.
        const auto draft=root/"Local/草稿",heldDraft=root.parent_path()/"fd-draft-held";
        fs::rename(draft,heldDraft);fs::create_directory(draft);
        mail::Message m;m.subject="Must reject";m.body="Must reject";bool rejected=false;
        try{selectedAccount->createDraft(m);}catch(const gg::registry::Error& e){rejected=e.code==gg::registry::Code::Reconfirm;}
        if(!rejected||!mail::children(draft,false).empty()||mail::children(heldDraft,false).size()!=2)return false;
        fs::remove(draft);fs::rename(heldDraft,draft);
        // Resource exhaustion must be a temporary, explained selection failure.
        std::vector<int> occupied;
        for(;;){const int fd=::open("/dev/null",O_RDONLY|O_CLOEXEC);if(fd<0)break;occupied.push_back(fd);}
        const bool exhausted=errno==EMFILE;
        selectByInput(root/"Mailbox1/草稿");
        const bool explained=!compose->isEnabled()&&ui.statusbar->currentMessage()==tr("利用できるファイル数が不足しています。他の処理を閉じて再試行してください。");
        for(int fd:occupied)::close(fd);
        if(!exhausted||!explained)return false;
        pressReload(false);
        if(selections.size()!=40||!selectByInput(root/"Local/草稿")||!compose->isEnabled())return false;
        // R2 must remain isolated even under the smaller descriptor limit.
        auto boxes=locator->list();auto local=std::find_if(boxes.begin(),boxes.end(),[&](const auto& box){return box.account==root/"Local";});
        if(local==boxes.end())return false;
        auto registered=locator->registerMailbox(local->token,locator->view().revision);
        auto tip=[&](const fs::path& path,const QString& name){
            auto snapshot=gg::generation::inspect({path,{},registered.profileId,locator->installationId(),name});
            mail::ensure(snapshot.heads.size()==1&&snapshot.pending.isEmpty()&&snapshot.uncertain.isEmpty());
            return path/"commits"/(snapshot.heads.first().toStdString()+".json");
        };
        const auto manifest=tip(root/".ggmail/profiles/default/catalog","catalog");
        const auto binding=tip(locator->config()/"profiles"/registered.profileId.toStdString()/"binding","binding");
        auto bytes=[](const fs::path& path){return mail::draft_detail::readFile(path,4*1024*1024);};
        const auto oldManifest=bytes(manifest),oldBinding=bytes(binding);
        const auto retained=root/"retained";fs::rename(root/"Local",retained);mail::makeFolder(root/"Local");
        for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(root/"Local"/name);
        pressReload(false);pressReload(true);
        auto restarted=std::make_shared<gg::registry::StorageLocator>(root,root.parent_path()/"config/gg-mail-v2");
        int isolated=0;
        for(const auto& box:restarted->list())if(box.account==root/"Local"||box.account==retained){if(box.writable||!box.needsReview)return false;++isolated;}
        if(isolated!=2||mail::children(retained/"草稿",false).size()!=2||!mail::children(root/"Local/草稿",false).empty())return false;
        if(!selectByInput(root/"Mailbox9/草稿")||!compose->isEnabled()||!cancelMigration(39))return false;
        mail::Message normal;normal.subject="R2 normal third target";normal.body="Independent";selectedAccount->createDraft(normal);
        if(mail::children(root/"Mailbox9/草稿",false).size()!=2||bytes(manifest)!=oldManifest||bytes(binding)!=oldBinding)return false;
        std::cout<<"FD limit="<<limit<<" normal="<<normalCount<<" migration="<<normalMigrationCount<<" isolated=0 saved="<<saved<<" othersUnchanged=38 iterations=10 before="<<before<<" after="<<after<<" maximum="<<maximum<<" R1=reject R2=reject R5=wait resource=transient+explained normalAfterR2="<<selections.size()<<" migrationAfterR2="<<migrationCount<<" isolatedAfterR2="<<isolated<<"\n";
        return before>=0&&after==before&&saved==2;
        }catch(const gg::registry::Error& e){std::cerr<<"FD failure stage="<<stage<<" code="<<int(e.code)<<std::endl;throw;}
        catch(...){std::cerr<<"FD failure stage="<<stage<<" nonregistry"<<std::endl;throw;}
    }
#endif

};

int main(int argc, char **argv) {
    ::umask(0077);
#ifdef GG_GENERATION_UI_TEST
    // Fork before Qt owns any thread or descriptor. This path is reachable
    // only by the existing synthetic self-test, never ordinary UI operation.
    int resourceTestLimit=0;rlim_t resourceTestHard=0;
    bool selfTest=false,japanese=false;
    for(int n=1;n<argc;++n){
        if(std::string_view(argv[n])=="--self-test")selfTest=true;
        if(n+1<argc&&std::string_view(argv[n])=="--lang"&&std::string_view(argv[n+1])=="ja")japanese=true;
    }
    if(selfTest&&japanese)for(int limit:{64,256}){
        struct rlimit parentBefore{};if(::getrlimit(RLIMIT_NOFILE,&parentBefore))return 6;
        const auto pid=::fork();if(pid<0)return 6;
        if(pid==0){struct rlimit value{};if(::getrlimit(RLIMIT_NOFILE,&value)||value.rlim_max<rlim_t(limit))return 6;
            resourceTestHard=value.rlim_max;value.rlim_cur=limit;if(::setrlimit(RLIMIT_NOFILE,&value))return 6;resourceTestLimit=limit;break;}
        int status=0;pid_t waited;
        do{waited=::waitpid(pid,&status,0);}while(waited<0&&errno==EINTR);
        if(waited!=pid||!WIFEXITED(status)||WEXITSTATUS(status)!=0)return 6;
        struct rlimit parentAfter{};if(::getrlimit(RLIMIT_NOFILE,&parentAfter)||
            parentBefore.rlim_cur!=parentAfter.rlim_cur||parentBefore.rlim_max!=parentAfter.rlim_max)return 6;
    }
#endif
    QApplication app(argc, argv);
    QApplication::setApplicationName("GG-Mail");
    QApplication::setApplicationVersion(QStringLiteral(GG_MAIL_VERSION));
    QStringList args = app.arguments();
    args.removeFirst();
    bool test = args.removeAll("--self-test") > 0;
    bool sample = args.removeAll("--demo") > 0 || test;
    QString code = language(QLocale::system().uiLanguages().value(0));
    QString path = QDir::home().filePath("MailData-GG2");
    if(!sample&&QFile::exists("/.flatpak-info")&&QDir::isAbsolutePath(qEnvironmentVariable("XDG_DATA_HOME")))
        path=QDir(qEnvironmentVariable("XDG_DATA_HOME")).filePath("gg-mail/MailData");
    while (!args.isEmpty()) {
        const auto option = args.takeFirst();
        if (option == "--lang" && !args.isEmpty()) {
            code = args.takeFirst();
            if (code != "ja" && code != "en" && code != "zh") return 2;
        } else if (option == "--data-dir" && !args.isEmpty() && !sample) {
            path = args.takeFirst();
            if(path!=QDir::cleanPath(path))return 2;
            if (!QDir::isAbsolutePath(path) || path == "/") return 2;
        } else {
            std::cerr << "mail-files [--lang ja|en|zh] [--demo | --data-dir /path | --self-test]\n";
            return 2;
        }
    }
    const auto localeId = code == "zh" ? "zh_CN" : code == "en" ? "en_US" : "ja_JP";
    QLocale::setDefault(QLocale(QString::fromLatin1(localeId)));
    QTranslator widgets, messages;
    if (widgets.load(QLocale(), "qtbase", "_", QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
        app.installTranslator(&widgets);
    if (code != "ja") {
        if (!messages.load(code == "zh" ? ":/i18n/mail_zh_CN.qm" : ":/i18n/mail_en.qm")) {
            std::cerr << "Translation resource unavailable.\n";
            return 3;
        }
        app.installTranslator(&messages);
    }
    try {
        std::unique_ptr<mail::runtime::Scope> runtime;
        if(sample){
            auto counter=std::make_shared<std::atomic<qulonglong>>(0);
            auto sources=std::make_shared<mail::runtime::Sources>(mail::runtime::Sources{
                [counter]{return QString("00000000-0000-4000-8000-%1").arg(counter->fetch_add(1)+1,12,16,QChar('0')).toStdString();},
                []{return std::time_t(946684800);}});
            runtime=std::make_unique<mail::runtime::Scope>(std::move(sources));
        }
        std::unique_ptr<QTemporaryDir> temp;
        if (sample) {
            temp = std::make_unique<QTemporaryDir>();
            mail::ensure(temp->isValid());
            path = temp->filePath("MailData");
        }
        fs::path root(path.toStdString());
        auto config=sample?fs::path(temp->filePath("config/gg-mail-v2").toStdString()):gg::registry::StorageLocator::configurationRoot();
        if(sample){
#ifdef GG_GENERATION_UI_TEST
            if(resourceTestLimit){
                auto source=root.parent_path()/"synthetic-source";
                mail::initialize(source);
                for(int i=1;i<40;++i){
                    const auto a=source/("Mailbox"+std::to_string(i));
                    mail::makeFolder(a);
                    for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(a/name);
                }
                gg::migration2::execute(gg::migration2::plan(source,root,config));
            }else
#endif
            gg::migration2::create(root,config);
        }else{
            auto format=gg::migration2::detect(root);
            if(format!=gg::migration2::Format::Ready&&format!=gg::migration2::Format::Legacy){
                fs::path target;
                if(!gg::setupStorage(nullptr,root,config,target))return 0;
                root=target;
            }
        }
        auto locator=std::make_shared<gg::registry::StorageLocator>(root,config);
        if (sample) {
            mail::Message m;
            m.from = "demo@example.org";
            m.to = "me@example.org";
            m.subject = QCoreApplication::translate("Window", "草稿の動作確認").toStdString();
            m.body = QCoreApplication::translate("Window", "このメールはデモ用です。終了するとデモ内の草稿は消えます。").toStdString()
                       + "\n\n日本語 / English / 中文";
            gg::Account(root/"Local",locator).createDraft(m);
        }
        std::function<QDateTime()> clock=[]{return QDateTime::currentDateTimeUtc();};
        if(sample){
            clock=[]{return QDateTime::fromSecsSinceEpoch(*mail::runtime::injectedTime()).toUTC();};
        }
        Window w(root, sample,locator,std::move(clock));
        w.show();
        if (test) {
            app.processEvents();
#ifdef GG_GENERATION_UI_TEST
            if(resourceTestLimit&&!w.checkResources(resourceTestLimit,resourceTestHard))return 4;
            if(!resourceTestLimit&&!w.checkHistory())return 4;
#else
            if(!w.check(code))return 4;
#endif
            std::cout << "PASS Qt " << qVersion() << " locale=" << code.toStdString() << '\n';
            return 0;
        }
        return app.exec();
    } catch (const std::exception&) {
        auto error = QCoreApplication::translate("Window", "保存先のフォルダとアクセス権限を確認してください。");
        if (test) std::cerr << error.toStdString() << '\n';
        else QMessageBox::critical(nullptr, "MailFiles", error);
        return 1;
    }
}
#include "main.moc"
