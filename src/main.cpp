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
#include <limits.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <QToolButton>
#include <QSaveFile>
#include "ui_mainwindow.h"

#include <QAction>
#include <QApplication>
#include <QDateTime>
#include <QDeadlineTimer>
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
#include <QProgressDialog>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <QTranslator>
#include <QTimer>

#include <iostream>
#include <exception>
#include <source_location>
#include <cstdio>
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
    bool invalidatingSelection=false,editingDraft=false;
    void invalidSelection(bool resource=false) noexcept {
        if(invalidatingSelection)return;
        QScopedValueRollback<bool> guard(invalidatingSelection,true);
        // 通知や再読込のシグナルより前に保存権限を取り消す。再読込失敗でも自動復帰させない。
        selectionState=SelectionState::AwaitSelection;
        folder=-1;
        selectedAccount.reset();
        selectedReference.reset();
        try{
            load(nullptr);
            reload();
            filters->aboutToShow();
        }catch(const gg::registry::Error& error){
            resource=resource||error.code==gg::registry::Code::Resource;
            std::fputs("GG-Mail: selection refresh failed\n",stderr);
        }catch(...){std::fputs("GG-Mail: selection reset failed\n",stderr);}
        try{
            ui.statusbar->showMessage(resource?
                tr("利用できるファイル数が不足しています。他の処理を閉じて再試行してください。"):
                tr("選択していた保存先が変更されました。一覧で保存先を選び直してください。"));
        }catch(...){std::fputs("GG-Mail: selection notification failed\n",stderr);}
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
        if (folder < 0||editingDraft||invalidatingSelection) return;
        QScopedValueRollback<bool> guard(editingDraft,true);
        auto selected=selectedAccount;
        if(!selected||selectionState!=SelectionState::Selected)return;
        fs::path account;
        gg::AccountReference editingTarget;
        try {
            if(!canStart(selected))return;
            account=directories.at(folder).account;
            editingTarget=selected->reference();
            gg::registry::require(account==selected->account&&selectedReference&&editingTarget==*selectedReference,
                                  gg::registry::Code::Reconfirm);
        }
        catch(const gg::registry::Error& error) {
            invalidSelection(error.code==gg::registry::Code::Resource);return;
        }catch(const fs::filesystem_error& error){
            invalidSelection(error.code()==std::errc::too_many_files_open||
                             error.code()==std::errc::too_many_files_open_in_system);return;
        }catch(...){invalidSelection();return;}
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
    // 自己試験専用。例外の再送出先は外側の試験処理か、親の保護済みコールバックに限る。
    struct UiFailure {
        const char* expected;
        const char* reason;
        std::source_location where;
    };
    static void expect(bool ok,const char* expected,const char* reason="条件不一致",
                       std::source_location where=std::source_location::current()) {
        if(!ok)throw UiFailure{expected,reason,where};
    }
    using Dialog=QPointer<QDialog>;
    struct UiDriver {
        enum class View { Generic, History, Migration, Draft, Message, Attachment };
        // 識別名は固定のものだけを記録する。画面文言や例外の what() は出力しない。
        struct Screen {
            const char* expected="-";
            const char* type="none";
            const char* name="none";
            const char* parent="-";
        };
        struct Watch {
            View view;
            QPointer<QWidget> owner;
            Dialog history;
            bool waiting=false;

            bool belongs(QWidget* w) const {
                for(auto* p=w->parentWidget();p;p=p->parentWidget()){
                    if(p==owner.data())return true;
                    if(p->isWindow()&&!qobject_cast<QDialog*>(p))return false;
                }
                return false;
            }
            bool historyBody(QWidget* w) const {
                return owner&&w&&w->metaObject()==&QDialog::staticMetaObject&&
                    w->objectName()=="historyDialog"&&w->parentWidget()==owner.data()&&
                    (!waiting||history.data()==w);
            }
            bool initialWait(QWidget* w,int seen) {
                if(view!=View::History||seen!=0||!w||w->metaObject()!=&QDialog::staticMetaObject||
                   w->objectName()!="historyInitialWait"||!w->property("ggWorkerWait").toBool()||
                   w->windowModality()!=Qt::ApplicationModal||
                   !historyBody(w->parentWidget()))return false;
                // 初期照合は親の exec() より前。観測後は同じ親だけを受け付ける。
                history=qobject_cast<QDialog*>(w->parentWidget());
                waiting=true;
                return true;
            }
            Screen describe(QWidget* w) const {
                Screen s;
                switch(view){
                case View::History:s.expected="QDialog#historyDialog";break;
                case View::Migration:s.expected="QDialog#empty";break;
                case View::Draft:s.expected="QDialog#empty";break;
                case View::Message:s.expected="QMessageBox#empty";break;
                case View::Attachment:s.expected="QFileDialog";break;
                case View::Generic:s.expected="QDialog";break;
                }
                if(!w)return s;
                s.type=w->metaObject()->className();
                const auto name=w->objectName();
                s.name=name.isEmpty()?"empty":"other";
                for(auto id:{"historyInitialWait","historyDialog","ruleManager","ruleEditor"})
                    if(name==id)s.name=id;
                if(view==View::History&&name=="historyInitialWait"){
                    s.expected="QDialog#historyInitialWait";
                    s.parent=historyBody(w->parentWidget())?"match":"mismatch";
                }else s.parent=owner&&w->parentWidget()==owner.data()?"match":"mismatch";
                return s;
            }
            // 失敗時にも作業中の画面、その親、他ウィンドウには触れない。
            bool closable(Dialog d) const {
                if(!d||!belongs(d)||!d->isVisible()||!d->isModal()||
                   qobject_cast<QProgressDialog*>(d.data())||d->property("ggWorkerWait").toBool())return false;
                for(auto* child:d->findChildren<QDialog*>())if(child->isVisible())return false;
                return true;
            }
            Dialog cleanupTarget() const {
                auto* modal=QApplication::activeModalWidget();
                if(modal&&modal!=owner.data()&&modal->isVisible())return qobject_cast<QDialog*>(modal);
                if(owner)for(auto* d:owner->findChildren<QDialog*>())if(closable(d))return d;
                return {};
            }
        };
        QString language,scenario="startup";
        const char* stage="初期画面";
        const char* firstStage=nullptr;
        Screen firstScreen;
        std::source_location firstWhere;
        std::exception_ptr first;
        QTimer* current=nullptr;

        explicit UiDriver(const QString& code):language(code) {}
        void record(const char* step,const Screen* screen=nullptr,
                    std::source_location where=std::source_location::current()) noexcept {
            if(first)return;
            first=std::current_exception();
            firstStage=step;
            firstWhere=where;
            if(screen)firstScreen=*screen;
        }
        void checkFailure() const {
            if(first)std::rethrow_exception(first);
        }
        bool run(const std::function<void()>& body) {
            try{body();checkFailure();return true;}
            catch(...){record(stage);}
            std::cerr<<"UI failure lang="<<language.toStdString()<<" case="<<scenario.toStdString()
                     <<" stage="<<firstStage<<" expected-screen="<<firstScreen.expected
                     <<" actual-screen="<<firstScreen.type<<"#"<<firstScreen.name
                     <<" parent="<<firstScreen.parent<<" file=src/main.cpp:";
            try{checkFailure();}
            catch(const UiFailure& e){
                std::cerr<<e.where.line()<<" expected="<<e.expected<<" reason="<<e.reason;
            }catch(const fs::filesystem_error& e){
                std::cerr<<firstWhere.line()<<" expected=合成ファイル操作の成功 reason=fs-code-"<<e.code().value();
            }catch(const gg::registry::Error& e){
                std::cerr<<firstWhere.line()<<" expected=対象操作の完了 reason=registry-code-"<<int(e.code);
            }catch(const std::exception&){
                std::cerr<<firstWhere.line()<<" expected=試験段階の完了 reason=標準例外";
            }catch(...){std::cerr<<firstWhere.line()<<" expected=試験段階の完了 reason=不明な例外";}
            std::cerr<<std::endl;
            return false;
        }

        // 同期的な exec() の範囲だけ監視する。子画面には固有の監視を置き、
        // 親の再入から同じ操作を繰り返さない。失敗後は対象ウィンドウ配下のみ閉じる。
        using Step=std::function<void(Dialog,int)>;
        void drive(QWidget* parent,const char* phase,const std::function<void()>& show,
                   const Step& handle={},int count=1,View view=View::Generic) {
            checkFailure();
            Watch watch{view,parent,{}};
            QScopedValueRollback<const char*> context(stage,phase);
            expect(watch.owner&&watch.owner->isVisible(),"操作対象の親画面");
            QTimer timer;
            QScopedValueRollback<QTimer*> scope(current,&timer);
            const QDeadlineTimer deadline(5000);
            timer.setSingleShot(true);
            int seen=0;
            Dialog processing;
            const auto connection=QObject::connect(&timer,&QTimer::timeout,&timer,[&]() noexcept {
                Screen screen;
                try{
                    timer.start(5);
                    auto* modal=QApplication::activeModalWidget();
                    screen=watch.describe(modal);
                    if(!first)expect(!deadline.hasExpired(),"画面操作の完了","期限超過");
                    if(current!=&timer)return;
                    if(!first){
                        expect(bool(watch.owner),"操作対象の親画面","親画面消滅");
                        if(!modal||modal==watch.owner.data()||!modal->isVisible())return;
                        expect(watch.belongs(modal),"対象画面の子ダイアログ","別のウィンドウ");
                        if(watch.initialWait(modal,seen))return;
                        expect(!modal->property("ggWorkerWait").toBool()&&modal->objectName()!="historyInitialWait",
                               "履歴の初期照合のみ","待機画面の段階・種別・識別名・親が不一致");
                        if(view!=View::Generic)expect(modal->parentWidget()==watch.owner.data(),"直接の親画面","親が不一致");
                        if(qobject_cast<QProgressDialog*>(modal)){
                            expect(view==View::Migration&&seen==0&&modal->windowModality()==Qt::ApplicationModal,
                                   "移行開始時の進捗画面","想定外の進捗画面");
                            return;
                        }
                        Dialog active=qobject_cast<QDialog*>(modal);
                        expect(bool(active),"対象のダイアログ","想定外の画面");
                        if(active==processing)return;
                        expect(!processing&&handle&&seen<count,"予定した画面のみ","想定外のダイアログ");
                        if(view==View::History)expect(watch.historyBody(modal),"履歴本体の種別・識別名・実体","想定外の画面");
                        QScopedValueRollback<Dialog> guard(processing,active);
                        handle(active,seen++);
                        checkFailure();
                        expect(!active||!active->isVisible(),"操作した画面が閉じる","操作後も表示中");
                        return;
                    }
                }catch(...){record(current==&timer?stage:phase,&screen);}
                if(current!=&timer)return;
                Dialog active;
                try{
                    active=watch.cleanupTarget();
                    if(watch.closable(active))active->reject();
                }
                catch(...){std::fputs("UI dialog rejection failed\n",stderr);}
                try{if(watch.closable(active))active->QDialog::done(QDialog::Rejected);}
                catch(...){std::fputs("UI dialog completion failed\n",stderr);}
            });
            expect(bool(connection),"監視接続");
            timer.start(0);
            expect(timer.isActive(),"監視タイマー開始");
            try{
                show();
                checkFailure();
                expect(!deadline.hasExpired(),"画面操作の完了","期限超過");
                expect(seen==(handle?count:0),"予定した全画面を確認","未到達");
            }catch(...){
                auto screen=watch.describe(nullptr);
                record(stage,&screen);
            }
            timer.stop();
            QObject::disconnect(connection);
            checkFailure();
        }

        // 注入条件の判定や交換用ファイル作成の失敗を、意図した障害として扱わない。
        // 障害だけを保存層に渡し、準備失敗は試験側にも残して以後の承認を止める。
        gg::registry::Checkpoint inject(std::function<bool(std::string_view)> prepare,
                                       gg::registry::Code code=gg::registry::Code::Io) {
            return [this,prepare=std::move(prepare),code](const char* point) {
                try{
                    checkFailure();
                    if(!prepare(point))return;
                }catch(...){
                    record("障害注入の準備");
                    throw gg::registry::Error(gg::registry::Code::Io);
                }
                throw gg::registry::Error(code);
            };
        }
    };

    template<class T> static QPointer<T> child(Dialog dialog,const char* name) {
        expect(dialog&&dialog->isVisible()&&dialog.data()==QApplication::activeModalWidget(),
               name,"対象画面が非表示または消滅");
        QPointer<T> part=dialog->findChild<T*>(name);
        expect(part&&part->isVisible(),name,"必要部品なし");
        return part;
    }
    static void click(QAbstractButton* button,const char* name) {
        expect(button&&button->isVisible()&&button->isEnabled(),name,"ボタンなしまたは操作不可");
        button->click();
    }
    static void message(Dialog dialog,const QString& title,const QString& text,bool question=false) {
        auto* box=qobject_cast<QMessageBox*>(dialog.data());
        expect(box&&box->isVisible()&&box==QApplication::activeModalWidget(),"通知画面","想定外の画面");
        expect(box->windowTitle()==title,"通知の表題","表題不一致");
        expect(box->text()==text,"通知の本文","本文不一致");
        expect(box->icon()==(question?QMessageBox::Question:QMessageBox::Warning),
               question?"Question":"Warning","通知種別不一致");
        const auto choice=question?QMessageBox::Yes:QMessageBox::Ok;
        const auto buttons=question?QMessageBox::Yes|QMessageBox::Cancel:QMessageBox::StandardButtons(QMessageBox::Ok);
        expect(box->standardButtons()==buttons&&box->buttons().size()==(question?2:1),
               question?"Yes/Cancel":"Ok","ボタン構成不一致");
        if(question){
            auto* cancel=box->button(QMessageBox::Cancel);
            expect(cancel&&cancel->isVisible()&&cancel->isEnabled(),"Cancel操作可能","取消ボタンなしまたは操作不可");
            expect(box->defaultButton()==cancel&&box->defaultButton()->isDefault(),"既定Cancel","既定ボタン不一致");
        }
        click(box->button(choice),question?"Yes":"Ok");
    }
    static QString changedWarning() {return tr("保存先が変更された可能性があります。入力内容を保持しています。「保存先を再確認」で現在の対象を確認してから保存してください。");}
    static QString preparationWarning() {return tr("保存先の準備中に失敗しました。草稿はまだ作成していません。入力内容を保持しています。「保存先を再確認」で同じ対象を確認して同期を完了してください。");}
    static QString uncertainWarning() {return tr("保存結果を確認できません。入力内容を保持しています。「保存結果を確認」で同じ草稿を確認してください。再保存は停止しています。");}

    template<class Body> void driveDraft(UiDriver& driver,Body body) {
        driver.drive(this,"新規草稿",[&]{
            expect(compose&&compose->isEnabled(),"草稿操作可能");
            compose->trigger();
        },[&](Dialog dialog,int){
            expect(dialog->metaObject()==&QDialog::staticMetaObject,"新規草稿ダイアログ","想定外の画面");
            expect(dialog->windowTitle()==tr("新規草稿"),"新規草稿の表題","表題不一致");
            body(dialog);
        },1,UiDriver::View::Draft);
    }
    static void finishDraft(Dialog dialog,const char* button) {
        const bool cancel=std::string_view(button)=="draftCancel";
        click(child<QPushButton>(dialog,button),button);
        expect(dialog&&!dialog->isVisible()&&dialog->result()==(cancel?QDialog::Rejected:QDialog::Accepted),
               cancel?"草稿取消":"草稿保存・結果確定");
    }
    static void draftWarning(UiDriver& driver,Dialog dialog,const QString& text,const char* action="draftSave") {
        driver.drive(dialog,action,[&]{click(child<QPushButton>(dialog,action),action);},[&](Dialog box,int){
            message(box,std::string_view(action)=="draftConfirmResult"?tr("保存結果を確認"):tr("保存できません"),text);
        },1,UiDriver::View::Message);
    }
    enum class Reconfirmation { Refused, Same, Changed };
    static void reconfirmDraft(UiDriver& driver,Dialog dialog,Reconfirmation expected) {
        // 合成 Local の事前条件で固定する。ここでは候補を列挙・解決しない。
        const bool refused=expected==Reconfirmation::Refused;
        const bool changed=expected==Reconfirmation::Changed;
        const char* phase=refused?"再確認拒否":changed?"変更後の再承認":"同一対象の通常確認";
        const auto title=refused?tr("保存できません"):tr("保存先を再確認");
        const auto text=refused?
            tr("保存先を確認できません。入力内容を保持しています。対象を復旧してから再確認してください。"):
            changed?
            tr("保存先の実体が変更されています。現在の「%1 / 草稿」を新しい保存先として確認しますか？ 入力内容を保持して、本人の保存操作を待ちます。").arg(tr("ローカル")):
            tr("現在の「%1 / 草稿」を保存先として確認しますか？ 入力内容を保持して、本人の保存操作を待ちます。").arg(tr("ローカル"));
        driver.drive(dialog,phase,[&]{click(child<QPushButton>(dialog,"draftReconfirm"),"draftReconfirm");},
            [&](Dialog box,int){message(box,title,text,!refused);},1,UiDriver::View::Message);
    }
    struct DraftFields {
        QString subject,body;
        fs::path attachment;
        void fill(UiDriver& driver,Dialog dialog) const {
            child<QLineEdit>(dialog,"draftFrom")->setText("sender@example.invalid");
            child<QLineEdit>(dialog,"draftTo")->setText("recipient@example.invalid");
            child<QLineEdit>(dialog,"draftSubject")->setText(subject);
            child<QPlainTextEdit>(dialog,"draftBody")->setPlainText(body);
            if(!attachment.empty()){
                driver.drive(dialog,"添付選択",[&]{click(child<QPushButton>(dialog,"draftAttachment"),"draftAttachment");},
                    [&](Dialog active,int){
                        QPointer<QFileDialog> chooser=qobject_cast<QFileDialog*>(active.data());
                        expect(chooser&&chooser->windowTitle()==tr("添付ファイルの選択")&&
                               chooser->fileMode()==QFileDialog::ExistingFile,"添付ファイル選択画面");
                        chooser->selectFile(display(attachment));
                        expect(chooser&&chooser->selectedFiles()==QStringList{display(attachment)},"合成添付の選択");
                        auto* box=chooser->findChild<QDialogButtonBox*>();
                        expect(box!=nullptr,"添付ファイル選択ボタン");
                        click(box->button(QDialogButtonBox::Open),"添付ファイルを開く");
                    },1,UiDriver::View::Attachment);
            }
            verify(dialog);
        }
        void verify(Dialog dialog,bool invalid=false) const {
            expect(child<QLineEdit>(dialog,"draftFrom")->text()=="sender@example.invalid"&&
                   child<QLineEdit>(dialog,"draftTo")->text()==(invalid?"badaddress":"recipient@example.invalid")&&
                   child<QLineEdit>(dialog,"draftSubject")->text()==subject&&
                   child<QPlainTextEdit>(dialog,"draftBody")->toPlainText()==body&&
                   (attachment.empty()||child<QPushButton>(dialog,"draftAttachment")->text()==
                       tr("添付を外す  %1").arg(display(attachment.filename()))),
                   "差出人・宛先・件名・本文・添付の保持");
        }
        void controls(Dialog dialog,bool save,bool frozen) const {
            verify(dialog);
            expect(child<QPushButton>(dialog,"draftSave")->isEnabled()==save&&
                   child<QPushButton>(dialog,"draftReconfirm")->isEnabled()==!frozen&&
                   child<QPushButton>(dialog,"draftConfirmResult")->isEnabled()==frozen&&
                   child<QPushButton>(dialog,"draftAttachment")->isEnabled()==!frozen,
                   "保存・再確認・結果確認・添付の有効状態");
            for(const auto* name:{"draftFrom","draftTo","draftSubject"}){
                auto edit=child<QLineEdit>(dialog,name);
                expect(edit->isEnabled()&&edit->isReadOnly()==frozen,name,"編集状態不一致");
            }
            auto edit=child<QPlainTextEdit>(dialog,"draftBody");
            expect(edit->isEnabled()&&edit->isReadOnly()==frozen,"本文の編集状態");
        }
        void checkFrozen(Dialog dialog) const {
            controls(dialog,false,true);
            auto input=[](QPointer<QWidget> edit){
                QKeyEvent key(QEvent::KeyPress,Qt::Key_X,Qt::NoModifier,"X");
                QApplication::sendEvent(edit,&key);
                expect(!edit.isNull(),"入力後も編集欄が存在する");
                QInputMethodEvent insertion;insertion.setCommitString("Synthetic pasted input");
                QApplication::sendEvent(edit,&insertion);
            };
            auto select=[](QPointer<QWidget> edit){
                edit->setFocus();
                expect(!edit.isNull(),"フォーカス後も編集欄が存在する");
                QKeyEvent key(QEvent::KeyPress,Qt::Key_A,Qt::ControlModifier);
                QApplication::sendEvent(edit,&key);
            };
            for(const auto* name:{"draftFrom","draftTo","draftSubject"}){
                auto edit=child<QLineEdit>(dialog,name);
                select(edit.data());expect(edit&&edit->hasSelectedText(),"読取専用欄で選択可能");
                input(edit.data());
            }
            auto bodyEdit=child<QPlainTextEdit>(dialog,"draftBody");
            select(bodyEdit.data());expect(bodyEdit&&bodyEdit->textCursor().hasSelection(),"読取専用本文で選択可能");
            input(bodyEdit.data());
            auto attach=child<QPushButton>(dialog,"draftAttachment");
            expect(!attach->isEnabled(),"結果不明時の添付変更禁止");
            attach->click(); // 無効なボタンに対する負の対照
            controls(dialog,false,true);
        }
    };

    void checkUiFailures(UiDriver& driver) {
        for(const auto* fault:{"missing","unexpected","rename"}){
            driver.scenario=QString("driver-%1").arg(fault);
            UiDriver probe(driver.language);
            QDialog dialog(this);
            bool detected=false;
            try{
                probe.drive(this,"自己試験の異常対照",[&]{dialog.exec();},[&](Dialog active,int){
                    if(std::string_view(fault)=="missing")child<QPushButton>(active,"draftSave");
                    else if(std::string_view(fault)=="unexpected")message(active,"GG-Mail","synthetic",true);
                    else fs::rename(root/"missing-review-source",root/"unused-review-target");
                });
            }catch(const UiFailure& error){
                detected=std::string_view(error.reason)==(std::string_view(fault)=="missing"?"必要部品なし":"想定外の画面");
            }catch(const fs::filesystem_error& error){
                detected=std::string_view(fault)=="rename"&&error.code()==std::errc::no_such_file_or_directory;
            }
            expect(detected&&probe.first&&!probe.current&&!dialog.isVisible()&&dialog.result()==QDialog::Rejected,
                   "異常を検出、最初の失敗を保持、クリックせず対象を閉じる");
        }
        for(bool wrongDefault:{false,true}){
            driver.scenario=wrongDefault?"driver-default":"driver-text";
            UiDriver probe(driver.language);
            const auto title=tr("保存先を再確認");
            QMessageBox box(QMessageBox::Question,title,wrongDefault?"synthetic":"synthetic extra",
                            QMessageBox::Yes|QMessageBox::Cancel,this);
            box.setDefaultButton(wrongDefault?QMessageBox::Yes:QMessageBox::Cancel);
            bool detected=false;
            try{
                probe.drive(this,"再確認の異常対照",[&]{box.exec();},[&](Dialog active,int){
                    message(active,title,"synthetic",true);
                },1,UiDriver::View::Message);
            }catch(const UiFailure& error){
                detected=std::string_view(error.reason)==(wrongDefault?"既定ボタン不一致":"本文不一致");
            }
            expect(detected&&probe.first&&!probe.current&&!box.isVisible()&&
                   box.clickedButton()!=box.button(QMessageBox::Yes),"本文や既定ボタンが異なるときは承認しない");
        }
    }
    bool selectByInput(const fs::path& path,bool keyboard=false,bool allowEmpty=false) {
        QPersistentModelIndex target;
        for(QTreeWidgetItemIterator walk(ui.folders);*walk;++walk){
            const auto data=(*walk)->data(0,Qt::UserRole);
            if(!data.isValid())continue;
            bool valid=false;
            const int index=data.toInt(&valid);
            expect(valid&&index>=0&&std::size_t(index)<directories.size(),"選択先インデックス");
            if(directories.at(index).path==path){target=ui.folders->indexFromItem(*walk);break;}
        }
        if(allowEmpty&&directories.empty()&&ui.folders->topLevelItemCount()==0)return false;
        expect(target.isValid(),"必要な選択項目","一覧から対象欠落");
        ui.folders->scrollToItem(ui.folders->itemFromIndex(target));ui.folders->setFocus();
        expect(target.isValid(),"フォーカス後に選択項目が存在");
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
            expect(action&&action->isEnabled(),"F5アクション");
            QObject receiver;
            const auto connection=connect(action,&QAction::triggered,&receiver,[&triggered]() noexcept {triggered=true;});
            expect(bool(connection),"F5接続");
            QKeyEvent event(QEvent::KeyPress,Qt::Key_F5,Qt::NoModifier);QApplication::sendEvent(this,&event);
            disconnect(connection);expect(triggered,"F5再読込到達");
        }else click(ui.reload,"再読込");
        QApplication::processEvents();
    }
    bool blockedActions(UiDriver& driver) {
        filters->aboutToShow();
        if(folder>=0||selectedAccount||ui.folders->currentItem()||!ui.folders->selectedItems().isEmpty()||
            compose->isEnabled()||ui.compose->isEnabled())return false;
        for(auto* action:filters->actions())if(!action->isSeparator()&&action->isEnabled())return false;
        driver.drive(this,"未選択時に操作禁止",[&]{
            QKeyEvent newKey(QEvent::KeyPress,Qt::Key_N,Qt::ControlModifier);
            QApplication::sendEvent(this,&newKey);driver.checkFailure();
            compose->trigger();driver.checkFailure();
            for(auto* action:filters->actions())if(!action->isSeparator()){
                action->trigger();
                driver.checkFailure();
            }
        });
        return !QApplication::activeModalWidget();
    }
    bool automaticSelectionBlocked(UiDriver& driver) {
        // Acquire both items after the final reload. A null child would make
        // setCurrentItem(nullptr) a no-op and skip the signal under test.
        auto* parent=ui.folders->topLevelItem(0);
        if(!parent||ui.folders->currentItem())return false;
        auto* child=parent->child(0);
        if(!child||!child->data(0,Qt::UserRole).isValid())return false;
        ui.folders->setCurrentItem(child);
        return blockedActions(driver);
    }

    bool g8(const QString& lang,UiDriver& driver){
        for(int kind=0;kind<3;kind++)for(bool draft:{false,true}){
            driver.scenario=QString("G8-%1-%2").arg(kind).arg(draft?"draft":"rules");
            driver.stage="交換準備";
            auto data=root.parent_path()/("g8-"+std::to_string(kind)+std::to_string(draft))/"mail";
            mail::makeFolder(data.parent_path());gg::migration2::create(data,data.parent_path()/"config/gg-mail-v2");
            auto l=std::make_shared<gg::registry::StorageLocator>(data,data.parent_path()/"config/gg-mail-v2");
            gg::Account a(data/"Local",l);a.save(a.book());
            Window w(data,true,l,now);w.show();QApplication::processEvents();
            expect(w.selectByInput(data/"Local/受信")&&w.ui.messages->rowCount()==1&&w.compose->isEnabled(),"受信1通、操作可能");
            auto path=kind==0?a.base:kind==1?data/"Local/草稿":data/"Local";
            fs::rename(path,data.parent_path()/"retained");mail::makeFolder(path);
            const auto status=w.ui.statusbar->currentMessage();
            driver.drive(&w,"交換先を拒否",[&]{
                auto* manage=w.findChild<QAction*>("manageRules");
                expect(manage&&manage->isEnabled()&&w.ui.compose->isEnabled(),"管理・草稿操作が可能");
                if(draft)w.ui.compose->click();else manage->trigger();
            });
            driver.stage="交換先の保護";
            expect(status!=w.ui.statusbar->currentMessage()&&w.blockedActions(driver)&&fs::is_empty(path),"通知・選択解除・書込みなし");
            w.activateWindow();QApplication::processEvents();w.pressReload(false);w.pressReload(true);
            expect(w.blockedActions(driver)&&fs::is_empty(path),"再読込後も書込みなし");
            fs::rename(path,data.parent_path()/"foreign");fs::rename(data.parent_path()/"retained",path);
            w.pressReload(true);
            driver.stage="元の実体へ復旧";
            expect(w.blockedActions(driver)&&w.automaticSelectionBlocked(driver),"自動選択禁止");
            std::cout<<"G8 lang="<<lang.toStdString()<<" target="<<kind<<" draft="<<draft<<" dialogs=0 notified="<<(status!=w.ui.statusbar->currentMessage())<<" compose="<<w.compose->isEnabled()<<" inbox="<<w.ui.messages->rowCount()<<" foreignEmpty="<<fs::is_empty(data.parent_path()/"foreign")<<std::endl;
            expect(w.selectByInput(data/"Local/受信",draft)&&w.inboxReady()&&fs::is_empty(data.parent_path()/"foreign"),
                   "明示再選択後に受信1通、本文・草稿操作あり、交換先不変");
        }
        return true;
    }
    bool inboxReady() const {
        return selectedAccount&&!batch.errors&&compose->isEnabled()&&ui.compose->isEnabled()&&
               ui.messages->rowCount()==1&&!ui.body->toPlainText().isEmpty();
    }
    bool check(const QString& code) {
        UiDriver driver(code);
        return driver.run([&]{
            checkUiFailures(driver);
            checkDrafts(code,driver);
            expect(g8(code,driver),"G8");
            checkReview03(code,driver);
            checkReview04Rules(code,driver);
            checkReview04Drafts(code,driver);
        });
    }
    void checkDrafts(const QString& code,UiDriver& driver) {
        driver.scenario="locale";
        const QString menu = code == "zh" ? "文件" : code == "en" ? "File" : "ファイル";
        const QString subject = code == "zh" ? "主题" : code == "en" ? "Subject" : "件名";
        const auto* header=ui.messages->horizontalHeaderItem(0);
        expect(filters->title()==(code=="zh"?"筛选":code=="en"?"Filters":"振り分け")&&
               fileMenu->title()==menu&&header&&header->text()==subject&&compose->isEnabled()&&ui.messages->rowCount()==1&&
               ui.body->toPlainText().contains("日本語 / English / 中文"),"メニュー・見出し・本文・草稿操作");
        ui.search->setText("ZZZ-NOT-FOUND");
        expect(!ui.messages->rowCount()&&ui.body->toPlainText().isEmpty(),"検索結果なし");
        ui.search->clear();expect(ui.messages->rowCount()==1,"検索解除後1通");
        const auto held=root.parent_path()/"selected-review-held";
        const auto attachment=root.parent_path()/"synthetic-attachment.txt";
        {QFile f(display(attachment));expect(f.open(QIODevice::WriteOnly)&&f.write("Synthetic attachment")==20&&f.flush(),"合成添付作成");}
        const DraftFields fields{"Retained synthetic input","Keep all input",attachment};
        auto restore=[&]{fs::remove_all(root/"Local");fs::rename(held,root/"Local");};
        for(bool doSave:{false,true}){
            driver.scenario=doSave?"exchange-save":"exchange-cancel";
            driver.stage="交換前の未登録Local";
            expect(demo&&selectedReference&&selectedReference->storage.account==root/"Local"&&
                   selectedReference->storage.legacyName=="Local"&&!selectedReference->storage.registered&&
                   selectedReference->storage.accountId.isEmpty()&&!selectedReference->storage.token.isEmpty()&&
                   selectedReference->legacyIdentity&&selectedReference->baseIdentity&&selectedReference->draftIdentity,
                   "未登録Localの候補・付随領域・草稿の実体あり");
            driveDraft(driver,[&](Dialog d){
                fields.fill(driver,d);
                driver.stage="Local交換";
                replaceLocal(root,held);
                draftWarning(driver,d,changedWarning());
                fields.controls(d,false,false);
                reconfirmDraft(driver,d,Reconfirmation::Refused);
                fields.controls(d,false,false);
                expect(mail::children(root/"Local/草稿",false).empty(),"交換先へ未保存");
                driver.stage="元のLocalへ復旧";
                fs::rename(root/"Local",root.parent_path()/"displaced");
                fs::rename(held,root/"Local");
                // 交換中の再確認で旧候補は失効済み。元の実体に戻しても新候補。
                reconfirmDraft(driver,d,Reconfirmation::Changed);
                fields.controls(d,true,false);
                expect(mail::children(root/"Local/草稿",false).size()==1&&
                       mail::children(root.parent_path()/"displaced/草稿",false).empty(),"再確認のみで追加なし");
                finishDraft(d,doSave?"draftSave":"draftCancel");
            });
            driver.stage="保存数・入力内容";
            expect(mail::children(root/"Local/草稿",false).size()==(doSave?2u:1u),"保存時のみ1通追加");
            expect(mail::children(root.parent_path()/"displaced/草稿",false).empty(),"取消・保存後も交換先へ未保存");
            if(doSave){
                int saved=0;
                for(auto path:mail::children(root/"Local/草稿",false)){
                    const auto msg=mail::readDraft(path);
                    saved+=msg.from=="sender@example.invalid"&&msg.to=="recipient@example.invalid"&&
                        msg.subject=="Retained synthetic input"&&msg.body=="Keep all input"&&
                        msg.attachments.size()==1&&msg.attachments.front()==attachment.filename();
                }
                expect(saved==1,"5項目が一致する保存は1回のみ");
            }
            driver.stage="再読込と再選択";
            fs::rename(root/"Local",held);
            fs::rename(root.parent_path()/"displaced",root/"Local");
            for(bool key:{false,false,true,true,false,true}){pressReload(key);expect(blockedActions(driver),"交換先拒否");}
            expect(mail::children(root/"Local/草稿",false).empty(),"再読込後も交換先へ未保存");
            restore();for(bool key:{true,false}){pressReload(key);expect(blockedActions(driver),"復旧直後は再選択待ち");}
            fs::rename(root/"Local",held);pressReload(false);pressReload(true);
            expect(directories.empty()&&ui.folders->topLevelItemCount()==0&&blockedActions(driver),"空一覧は選択なし");
            fs::rename(held,root/"Local");pressReload(false);expect(blockedActions(driver),"自動復帰禁止");
            struct stat rootMode{};expect(!::stat(root.c_str(),&rootMode)&&!::chmod(root.c_str(),0775),"権限変更");
            pressReload(false);const bool failedBlocked=blockedActions(driver);
            expect(!::chmod(root.c_str(),rootMode.st_mode&07777)&&failedBlocked,"読込失敗で解除・権限復旧");
            pressReload(true);expect(blockedActions(driver)&&automaticSelectionBlocked(driver),"自動シグナルで復帰しない");
            expect(selectByInput(root/"Local/草稿",doSave)&&compose->isEnabled(),"本人による草稿選択");
            const auto reference=selectedAccount->reference();pressReload(false);pressReload(true);
            expect(selectedAccount&&selectedAccount->reference()==reference&&compose->isEnabled(),"再読込後も同一選択");
        }
        for(bool cancelUnknown:{true,false}){
            driver.scenario=cancelUnknown?"uncertain-cancel":"uncertain-confirm";
            const auto beforeFiles=mail::children(root/"Local/草稿",false);
            bool once=false;
            QScopedValueRollback<gg::registry::Checkpoint> injection(operationCheckpoint,[&](const char* stage){
                if(std::string_view(stage)=="after-rename"&&!once){once=true;throw std::runtime_error("synthetic sync boundary");}
            });
            driveDraft(driver,[&](Dialog d){
                fields.fill(driver,d);
                draftWarning(driver,d,uncertainWarning());
                fields.checkFrozen(d);
                const auto files=mail::children(root/"Local/草稿",false);
                expect(once&&files.size()==beforeFiles.size()+1,"rename後の注入、1通のみ");
                if(cancelUnknown){
                    const auto newest=std::find_if(files.begin(),files.end(),[&](const auto& file){return std::find(beforeFiles.begin(),beforeFiles.end(),file)==beforeFiles.end();});
                    expect(newest!=files.end(),"新規草稿を特定");
                    const auto original=*newest,heldResult=root.parent_path()/"uncertain-result-held.eml";
                    driver.stage="結果不明の草稿退避";
                    fs::rename(original,heldResult);
                    for(int retry=0;retry<2;++retry) {
                        draftWarning(driver,d,tr("保存結果をまだ確認できません。入力内容を保持しています。重複を防ぐため再保存を停止しています。"),"draftConfirmResult");
                        fields.checkFrozen(d);
                    }
                    finishDraft(d,"draftCancel");
                    fs::rename(heldResult,original);
                }else finishDraft(d,"draftConfirmResult");
            });
            driver.stage="結果不明時の重複防止";
            const auto files=mail::children(root/"Local/草稿",false);
            expect(files.size()==beforeFiles.size()+1,"追加は1通のみ");
            const auto newest=std::find_if(files.begin(),files.end(),[&](const auto& file){return std::find(beforeFiles.begin(),beforeFiles.end(),file)==beforeFiles.end();});
            expect(newest!=files.end(),"新規草稿を特定");
            const auto original=mail::readDraft(*newest);
            expect(original.subject=="Retained synthetic input"&&original.body=="Keep all input"&&original.attachments.size()==1,"草稿の再読込");
        }
        std::cout<<"UI recovery locale="<<code.toStdString()<<" repeatedReload=13x2 explicitSelection=mouse+keyboard retained=5fields cancelAdded=0 retryAdded=1 uncertainConfirmed=1 uncertainUnavailable=blocked+cancel frozen=4editors+attachment keyAndTextInsertion=blocked copySelection=available\n";
        expect(mail::children(root/"Local/草稿",false).size()==4&&ui.messages->rowCount()==4&&
               language("fr-FR")=="ja"&&language("zh-Hans-CN")=="zh"&&language("en_US")=="en","草稿4通・言語判定");
    }
    static void replaceLocal(const fs::path& data,const fs::path& held) {
        fs::rename(data/"Local",held);mail::makeFolder(data/"Local");
        for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(data/"Local"/name);
    }

    static void cancelRuleDialog(Dialog dialog) {
        expect(dialog&&dialog.data()==QApplication::activeModalWidget(),"ルール画面が表示中");
        for(auto* box:dialog->findChildren<QDialogButtonBox*>())for(auto* button:box->buttons()){
            if(box->buttonRole(button)==QDialogButtonBox::RejectRole&&button->isVisible()){
                click(button,"ルール取消");
                expect(dialog&&!dialog->isVisible()&&dialog->result()==QDialog::Rejected,"ルール取消完了");
                return;
            }
        }
        expect(false,"ルール取消ボタン","必要部品なし");
    }
    void checkReview04Rules(const QString& code,UiDriver& driver) {
        auto tree=[](const fs::path& path) {
            std::map<std::string,std::string> result;
            if(fs::exists(path))for(const auto& entry:fs::recursive_directory_iterator(path))
                result[entry.path().lexically_relative(path).native()]=entry.is_directory()?"directory":
                    mail::draft_detail::readFile(entry.path(),128*1024*1024);
            return result;
        };
        for(const auto* scenario:{"normal","external","exchange","internal-failure","folder-cancel","owned-exchange"}) {
            driver.scenario=QString("review04-rules-%1").arg(scenario);
            driver.stage="初期選択";
            const auto data=root.parent_path()/(std::string("review04-rules-")+scenario)/"mail";
            mail::makeFolder(data.parent_path());gg::migration2::create(data,data.parent_path()/"config/gg-mail-v2");
            auto storage=std::make_shared<gg::registry::StorageLocator>(data,data.parent_path()/"config/gg-mail-v2");
            if(std::string_view(scenario)=="exchange"){gg::Account setup(data/"Local",storage);setup.save(setup.book());}
            auto probe=std::make_unique<Window>(data,true,storage,now);probe->show();QApplication::processEvents();
            expect(probe->selectByInput(data/"Local/受信")&&probe->inboxReady(),"受信1通を選択");
            const auto base=probe->selectedAccount->base;
            const bool external=std::string_view(scenario)=="external"||std::string_view(scenario)=="exchange"||std::string_view(scenario)=="owned-exchange";
            const bool internal=std::string_view(scenario)=="internal-failure"||std::string_view(scenario)=="owned-exchange";
            bool injected=false,folderCreated=false;std::map<std::string,std::string> foreign;
            auto exchange=[&] {
                if(fs::exists(base))fs::rename(base,base.parent_path()/"held-base");
                fs::create_directories(base);QFile marker(display(base/"marker.txt"));
                expect(marker.open(QIODevice::WriteOnly)&&marker.write("Synthetic marker")==16&&marker.flush(),"交換先の印作成");
                marker.close();foreign=tree(base);
                expect(foreign.contains("marker.txt"),"交換先の印が存在");
            };
            QScopedValueRollback<gg::registry::Checkpoint> injection(probe->operationCheckpoint);
            if(internal)probe->operationCheckpoint=driver.inject([&](std::string_view stage) {
                if(injected||stage!="after-lock")return false;
                if(external)exchange();
                injected=true;return true;
            });
            const int rounds=std::string_view(scenario)=="normal"?2:1;
            for(int round=0;round<rounds;++round) {
                driver.scenario=QString("review04-rules-%1-%2").arg(scenario).arg(round+1);
                int warnings=0;
                QPointer<QAction> manage=probe->findChild<QAction*>("manageRules");
                expect(manage&&manage->isEnabled(),"ルール管理操作可能");
                driver.drive(probe.get(),"ルール管理",[&]{manage->trigger();},[&](Dialog dialog,int step){
                    if(step==1){
                        message(dialog,"GG-Mail",tr("処理できません。入力ファイル、設定、フォルダの変更やアクセス権を確認し、再読み込みしてください。"));
                        ++warnings;
                        return;
                    }
                    expect(dialog->objectName()=="ruleManager","ルール管理画面");
                    if(external&&!internal){exchange();injected=true;}
                    if(std::string_view(scenario)=="folder-cancel") {
                        driver.drive(dialog,"ルール追加",[&]{click(child<QPushButton>(dialog,"addRule"),"addRule");},
                            [&](Dialog editor,int){
                                expect(editor->objectName()=="ruleEditor","ルール編集画面");
                                auto action=child<QComboBox>(editor,"actionType");
                                expect(action->isEnabled()&&action->findData("move")>=0,"移動操作");
                                action->setCurrentIndex(action->findData("move"));
                                auto folders=child<QComboBox>(editor,"actionValue");
                                expect(folders->isEnabled()&&folders->findData("受信")>=0,"移動先の受信");
                                folders->setCurrentIndex(folders->findData("受信"));
                                driver.drive(editor,"フォルダ作成",[&]{click(child<QPushButton>(editor,"newFolder"),"newFolder");},
                                    [&](Dialog active,int){
                                        QPointer<QInputDialog> name=qobject_cast<QInputDialog*>(active.data());
                                        expect(name&&name->inputMode()==QInputDialog::TextInput&&
                                               name->windowTitle()==QCoreApplication::translate("Filters","新しいフォルダ"),"フォルダ名の入力画面");
                                        name->setTextValue("CreatedThenCancelled");
                                        expect(name&&name->textValue()=="CreatedThenCancelled","合成フォルダ名");
                                        auto* box=name->findChild<QDialogButtonBox*>();
                                        expect(box!=nullptr,"フォルダ名の確認ボタン");
                                        click(box->button(QDialogButtonBox::Ok),"フォルダ名確定");
                                    });
                                expect(probe->selectedAccount&&probe->selectedAccount->folders().contains("受信/CreatedThenCancelled"),"取消前のフォルダ作成");
                                folderCreated=true;
                                cancelRuleDialog(editor);
                            });
                        cancelRuleDialog(dialog);
                    }else{
                        click(child<QPushButton>(dialog,"saveRules"),"saveRules");
                        expect(dialog&&!dialog->isVisible()&&dialog->result()==QDialog::Accepted,"ルール保存を選択");
                    }
                },external||internal?2:1);
                driver.stage="保存後の選択と書込み先";
                const bool selected=probe->folder>=0&&probe->directories.at(probe->folder).path==data/"Local/受信";
                const bool preserved=external&&tree(base)==foreign;
                if(external) {
                    expect(injected&&preserved&&!selected&&!probe->compose->isEnabled()&&probe->blockedActions(driver),"交換拒否・外部不変");
                    probe->pressReload(false);probe->pressReload(true);
                    expect(probe->blockedActions(driver)&&probe->ui.folders->topLevelItemCount()==0&&probe->directories.empty(),"再読込後は空一覧");
                    expect(probe->blockedActions(driver)&&!probe->selectByInput(data/"Local/受信",true,true)&&
                           probe->blockedActions(driver)&&tree(base)==foreign,"空一覧を選択不可・交換先不変");
                    const auto retained=base.parent_path()/"retained-foreign";
                    fs::rename(base,retained);
                    fs::rename(base.parent_path()/"held-base",base);probe->pressReload(true);
                    expect(probe->blockedActions(driver)&&probe->automaticSelectionBlocked(driver),"自動復帰禁止");
                    expect(probe->selectByInput(data/"Local/受信",true)&&probe->inboxReady()&&
                           probe->selectedAccount->base==base&&tree(retained)==foreign,"明示再選択で受信1通・本文・草稿操作、交換先不変");
                    probe->filters->aboutToShow();
                    expect(manage&&manage->isEnabled(),"再選択後にルール管理可能");
                }else {
                    expect(selected&&probe->inboxReady(),"同一保存先の選択と受信1通を維持");
                    expect(probe->ui.statusbar->currentMessage()!=tr("選択していた保存先が変更されました。一覧で保存先を選び直してください。"),"誤った変更通知なし");
                    if(std::string_view(scenario)=="normal")expect(!warnings&&!probe->selectedAccount->history().isEmpty(),"正常保存・履歴あり");
                    if(internal)expect(injected&&warnings==1&&probe->selectedAccount->history().isEmpty(),"注入失敗の警告1件・履歴なし");
                    if(std::string_view(scenario)=="folder-cancel")expect(folderCreated&&!warnings&&probe->selectedAccount->history().isEmpty(),"フォルダ作成後取消・履歴なし");
                }
                std::cout<<"REVIEW04 UI locale="<<code.toStdString()<<" rules="<<scenario<<" round="<<round+1<<" preserved-selection="<<(!external&&selected)
                    <<" inbox="<<probe->ui.messages->rowCount()<<" body="<<!probe->ui.body->toPlainText().isEmpty()<<" compose="<<probe->compose->isEnabled()
                    <<" warnings="<<warnings<<" foreignUnchanged="<<preserved<<" auto-return="<<(external?"blocked":"same-target")<<"\n";
            }
        }
    }
    std::unique_ptr<Window> draftFixture(UiDriver& driver,const std::string& name) {
        driver.scenario=text(name);
        driver.stage="合成データ準備";
        const auto data=root.parent_path()/name/"MailData";
        mail::makeFolder(data.parent_path());
        gg::migration2::create(data,data.parent_path()/"config/gg-mail-v2");
        auto storage=std::make_shared<gg::registry::StorageLocator>(data,data.parent_path()/"config/gg-mail-v2");
        auto window=std::make_unique<Window>(data,true,std::move(storage),now);
        window->show();QApplication::processEvents();
        expect(window->selectedAccount&&window->compose->isEnabled(),"初期選択・草稿操作");
        return window;
    }
    void checkReview03(const QString& code,UiDriver& driver) {
        auto fixture=[&](const std::string& name){return draftFixture(driver,"review03-ui-"+name);};
        const DraftFields fields{"Review03 synthetic subject","Review03 synthetic body",root.parent_path()/"synthetic-attachment.txt"};
        auto emls=[](const fs::path& data) {return fs::exists(data/"Local/草稿")?mail::children(data/"Local/草稿",false).size():std::size_t(0);};
        for(const auto& scenario:{"invalid","internal","exchange"}) {
            auto probe=fixture(scenario);
            const auto base=probe->selectedAccount->base;
            expect(fs::exists(base)&&!emls(probe->root),"初期保存先と草稿0通");
            const auto baseTime=fs::last_write_time(base);
            const bool invalid=std::string_view(scenario)=="invalid",exchange=std::string_view(scenario)=="exchange";
            bool fired=false;
            QScopedValueRollback<gg::registry::Checkpoint> injection(probe->operationCheckpoint);
            if(!invalid)probe->operationCheckpoint=driver.inject([&](std::string_view stage){
                if(fired||stage!="after-lock")return false;
                if(exchange)replaceLocal(probe->root,probe->root.parent_path()/"original-local");
                fired=true;return true;
            });
            probe->driveDraft(driver,[&](Dialog d){
                fields.fill(driver,d);
                if(invalid)child<QLineEdit>(d,"draftTo")->setText("badaddress");
                draftWarning(driver,d,invalid?tr("アドレス、本文（1 MiBまで）、添付、フォルダの権限と空き容量を確認してください。"):preparationWarning());
                expect(fired==!invalid,"意図したafter-lock注入のみ発生");
                fields.verify(d,invalid);
                finishDraft(d,"draftCancel");
            });
            driver.stage="取消後の選択";
            expect(!emls(probe->root),"失敗時に追加なし");
            const bool chosen=probe->selectByInput(probe->root/"Local/受信",false,exchange);
            if(exchange)expect(!chosen&&!probe->compose->isEnabled(),"交換先拒否");
            else expect(chosen&&probe->inboxReady()&&(!invalid||fs::last_write_time(base)==baseTime),"正常先を選択可能・不正入力では不変");
            std::cout<<"REVIEW03 UI locale="<<code.toStdString()<<" item=5 scenario="<<scenario<<" inbox="<<probe->ui.messages->rowCount()<<
                " errors="<<probe->batch.errors<<" compose="<<probe->compose->isEnabled()<<" added="<<emls(probe->root)<<" ownedBase="<<fs::exists(base)<<"\n";
        }
        for(bool key:{false,true}) {
            auto probe=fixture(key?"reload-key":"reload-button");
            const auto held=probe->root.parent_path()/"original-local";
            replaceLocal(probe->root,held);
            probe->pressReload(key);
            expect(probe->blockedActions(driver)&&!probe->selectByInput(probe->root/"Local/受信",key,true),"再読込で交換先拒否");
            fs::rename(probe->root/"Local",probe->root.parent_path()/"foreign");
            fs::rename(held,probe->root/"Local");probe->pressReload(key);
            expect(probe->blockedActions(driver)&&probe->selectByInput(probe->root/"Local/受信",key)&&probe->inboxReady(),"本人の再選択で受信・本文・草稿操作");
            std::cout<<"REVIEW03 UI locale="<<code.toStdString()<<" item=7 reloads=1 input="<<(key?"key":"mouse")<<" inbox=1 errors=0 compose=1\n";
        }
        for(const auto* phase:{"base","draft"})for(const auto* action:{"retry","cancel","continued","exchange"}) {
            auto probe=fixture(std::string("prepare-")+phase+"-"+action);
            if(std::string_view(phase)=="draft") {
                probe->pressReload(false);
                expect(probe->selectByInput(probe->root/"Local/受信"),"草稿準備対象を選択");
            }
            const bool retry=std::string_view(action)=="retry",cancel=std::string_view(action)=="cancel";
            const bool continued=std::string_view(action)=="continued";
            bool failed=false,resync=false;
            QScopedValueRollback<gg::registry::Checkpoint> injection(probe->operationCheckpoint,driver.inject([&](std::string_view stage) {
                expect(bool(probe->selectedAccount),"注入対象の選択");
                const bool target=std::string_view(phase)=="base"?
                    stage=="before-preparation-sync"&&fs::exists(probe->selectedAccount->base):stage=="before-draft-directory-sync";
                if(target&&!failed){failed=true;return true;}
                if(continued&&stage=="before-preparation-resync"){resync=true;return true;}
                return false;
            }));
            probe->driveDraft(driver,[&](Dialog d){
                fields.fill(driver,d);
                draftWarning(driver,d,preparationWarning());
                fields.controls(d,false,false);
                expect(failed&&!emls(probe->root),"初回注入・追加なし");
                if(cancel){finishDraft(d,"draftCancel");return;}
                if(std::string_view(action)=="exchange")replaceLocal(probe->root,probe->root.parent_path()/"original-local");
                reconfirmDraft(driver,d,retry?Reconfirmation::Same:Reconfirmation::Refused);
                fields.controls(d,retry,false);
                expect(resync==continued&&!emls(probe->root),"再同期失敗の到達・再確認のみで追加なし");
                finishDraft(d,retry?"draftSave":"draftCancel");
            });
            driver.stage="再試行の追加数";
            expect(emls(probe->root)==(retry?1u:0u),"明示保存時のみ追加");
            if(cancel)expect(probe->selectByInput(probe->root/"Local/受信")&&probe->inboxReady(),"取消後の受信選択");
            std::cout<<"REVIEW03 UI locale="<<code.toStdString()<<" item=6 phase="<<phase<<" action="<<action<<
                " failedAdded=0 reconfirmAdded=0 finalAdded="<<emls(probe->root)<<" retained=5 controls=actionable\n";
        }
        for(const auto* scenario:{"precommit","post-sync","post-exchange"}) {
            auto probe=fixture(std::string("uncertain-")+scenario);
            bool injected=false;
            const bool precommit=std::string_view(scenario)=="precommit",exchange=std::string_view(scenario)=="post-exchange";
            const auto held=probe->root.parent_path()/"original-draft.eml";
            fs::path foreignFile;struct stat foreignIdentity{};std::string foreignContent;
            QScopedValueRollback<gg::registry::Checkpoint> injection(probe->operationCheckpoint,driver.inject([&](std::string_view stage) {
                const std::string_view expected=precommit?"before-rename":exchange?"after-rename":"before-dir-sync";
                if(injected||stage!=expected)return false;
                if(exchange) {
                    const auto files=mail::children(probe->root/"Local/草稿",false);
                    expect(files.size()==1,"公開された1通を交換");
                    fs::rename(files.front(),held);
                    expect(fs::copy_file(held,files.front())&&!::chmod(files.front().c_str(),0600),"交換先ファイル準備");
                    foreignFile=files.front();expect(!::stat(foreignFile.c_str(),&foreignIdentity),"交換先の実体記録");
                    foreignContent=mail::draft_detail::readFile(foreignFile,1024*1024);
                }
                injected=true;return true;
            },gg::registry::Code::Uncertain));
            probe->driveDraft(driver,[&](Dialog d){
                fields.fill(driver,d);
                draftWarning(driver,d,precommit?preparationWarning():uncertainWarning());
                expect(injected,"所定の障害注入に到達");
                fields.controls(d,false,!precommit);
                if(precommit){
                    expect(!emls(probe->root),"公開前は未保存");
                    reconfirmDraft(driver,d,Reconfirmation::Same);
                    fields.controls(d,true,false);
                    expect(!emls(probe->root),"再確認だけでは未保存");
                    probe->operationCheckpoint={};
                    finishDraft(d,"draftSave");
                }else if(!exchange)finishDraft(d,"draftConfirmResult");
                else{
                    draftWarning(driver,d,tr("保存結果をまだ確認できません。入力内容を保持しています。重複を防ぐため再保存を停止しています。"),"draftConfirmResult");
                    fields.controls(d,false,true);
                    expect(fs::exists(held),"結果確認で原本を保持");
                    finishDraft(d,"draftCancel");
                }
            });
            driver.stage="結果確定後の保護";
            expect(emls(probe->root)==1,"結果確定後も1通");
            if(exchange) {
                struct stat current{};
                expect(!::stat(foreignFile.c_str(),&current)&&current.st_dev==foreignIdentity.st_dev&&current.st_ino==foreignIdentity.st_ino&&
                       mail::draft_detail::readFile(foreignFile,1024*1024)==foreignContent,"交換先の同一性・内容を保持");
            }
            std::cout<<"REVIEW03 UI locale="<<code.toStdString()<<" item="<<(exchange?3:6)<<
                " scenario="<<scenario<<" finalAdded=1 duplicate=0 foreignDeleted=0 retained=5 result="<<
                (exchange?"blocked+cancel":"confirmed")<<"\n";
        }
    }

    void checkReview04Drafts(const QString& code,UiDriver& driver) {
        auto emls=[](const fs::path& data) {
            if(!fs::exists(data/"Local/草稿"))return std::size_t(0);
            const auto files=mail::children(data/"Local/草稿",false);
            return std::size_t(std::count_if(files.begin(),files.end(),[](const auto& file){
                return file.extension()==".eml"&&file.filename().native().starts_with("draft-");}));
        };
        for(bool legacy:{false,true})for(bool exchange:{false,true}){
            auto probe=draftFixture(driver,std::string("review04-draft-ui-")+(legacy?"legacy":"base")+(exchange?"-exchange":"-continue"));
            if(legacy){probe->pressReload(false);
                expect(probe->selectByInput(probe->root/"Local/受信"),"受信を選択");}
            bool fault=true;int attempts=0;
            const auto boundary=legacy?"before-draft-directory-sync":"before-preparation-sync";
            QScopedValueRollback<gg::registry::Checkpoint> injection(probe->operationCheckpoint,driver.inject([&](std::string_view stage){
                if(stage!=boundary)return false;
                ++attempts;
                return fault;
            }));
            auto failAndCancel=[&](const QString& body,bool replaceTarget) {
                const DraftFields fields{"Review04 draft preparation",body,{}};
                probe->driveDraft(driver,[&](Dialog dialog){
                    fields.fill(driver,dialog);
                    if(replaceTarget){
                        expect(bool(probe->selectedAccount),"交換対象の選択");
                        const auto target=legacy?probe->root/"Local/草稿":probe->selectedAccount->base;
                        fs::rename(target,target.parent_path()/"retained-review04-preparation");mail::makeFolder(target);
                        std::ofstream marker(target/"foreign-marker",std::ios::binary);
                        marker<<"Synthetic replacement";
                        marker.close();expect(bool(marker),"交換先の印を作成");
                    }
                    draftWarning(driver,dialog,replaceTarget?changedWarning():preparationWarning());
                    fields.controls(dialog,false,false);
                    finishDraft(dialog,"draftCancel");
                });
                expect(!emls(probe->root),"準備失敗後の取消で追加なし");
            };
            failAndCancel("Cancelled first body",false);
            expect(attempts==1&&probe->selectByInput(probe->root/"Local/受信")&&probe->compose->isEnabled(),"初回失敗・再選択");
            if(exchange){
                const auto baseBefore=probe->selectedAccount->base;
                failAndCancel("Replacement must remain untouched",true);
                expect(attempts==1&&(!probe->selectedAccount||!probe->selectedAccount->writable()),"交換先で再試行禁止");
                const auto target=legacy?probe->root/"Local/草稿":baseBefore;
                std::ifstream marker(target/"foreign-marker",std::ios::binary);
                expect(std::string(std::istreambuf_iterator<char>(marker),{})=="Synthetic replacement","交換先の印を保持");
                std::cout<<"REVIEW04 UI locale="<<code.toStdString()<<" F4 parent="<<(legacy?"legacy":"accounts")<<
                    " scenario=exchange initial-failure=1 cancelled=1 external-write=0 final-eml=0 retained=2\n";
                continue;
            }
            failAndCancel("Explicit second body",false);
            expect(attempts==2&&probe->selectByInput(probe->root/"Local/受信")&&probe->compose->isEnabled(),"2回目の失敗・再選択");
            fault=false;
            probe->driveDraft(driver,[&](Dialog dialog){
                DraftFields{"Review04 draft preparation","Explicit second body",{}}.fill(driver,dialog);
                finishDraft(dialog,"draftSave");
            });
            driver.stage="復旧後の保存";
            expect(attempts==3&&emls(probe->root)==1,"復旧後1通のみ");
            const auto saved=mail::children(probe->root/"Local/草稿",false);
            expect(!saved.empty()&&mail::readDraft(saved.front()).body=="Explicit second body","再入力した本文だけを保存");
            std::cout<<"REVIEW04 UI locale="<<code.toStdString()<<" F4 parent="<<(legacy?"legacy":"accounts")<<
                " scenario=continued-cancel-recover first-attempts=1 second-attempts=1 continued-eml=0 recovered-eml=1 old-body=0\n";
        }
    }

#ifdef GG_GENERATION_UI_TEST
    static std::map<fs::path,std::string> snapshot(const fs::path& account) {
        std::map<fs::path,std::string> result;
        for(const auto& entry:fs::recursive_directory_iterator(account)){
            if(entry.is_directory())result.emplace(entry.path().lexically_relative(account),"directory");
            else if(entry.is_regular_file())result.emplace(entry.path().lexically_relative(account),mail::draft_detail::readFile(entry.path(),1024*1024));
            else throw std::runtime_error("unexpected synthetic entry");
        }
        return result;
    }
    void checkDraftTarget(UiDriver& driver){
        driver.scenario="S3-05";
        driver.stage="正常先と検査対象の準備";
        const auto work=root.parent_path()/"draft-start",source=work/"source",data=work/"mail",config=work/"config/gg-mail-v2";
        mail::makeFolder(work);mail::initialize(source);mail::makeFolder(source/"Other");
        for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(source/"Other"/name);
        gg::migration2::execute(gg::migration2::plan(source,data,config));
        auto storage=std::make_shared<gg::registry::StorageLocator>(data,config);
        const auto local=data/"Local",other=data/"Other",parent=local/"受信/Billing";
        mail::Message m;m.subject="Other";m.body="Other synthetic draft";
        gg::Account(other,storage).createDraft(m);
        Window probe(data,true,storage,now);probe.show();QApplication::processEvents();
        gg::Account target(local,storage);
        target.createFolder("受信/Billing/Virtual");
        const auto original=snapshot(local),metadata=snapshot(target.base),independent=snapshot(other);
        probe.pressReload(false);
        for(const auto* fault:{"missing","collision","enumeration"}){
            driver.scenario=QString("S3-05-%1").arg(fault);
            driver.stage="変更前の選択";
            expect(probe.selectByInput(local/"受信")&&probe.inboxReady()&&probe.selectedAccount->folders().contains("受信/Billing/Virtual"),
                   "仮想下位フォルダと親が正常");
            const bool missing=std::string_view(fault)=="missing",collision=std::string_view(fault)=="collision";
            // 検査権限に依存せず、最後の1段だけを mkdirat で作り、絶対パス列挙を失敗させる。
            struct ExtraEntry {
                int dir=-1;
                std::string name=std::string(240,'x');
                bool created=false;
                ~ExtraEntry(){if(created)::unlinkat(dir,name.c_str(),AT_REMOVEDIR);if(dir>=0)::close(dir);}
            } extra;
            if(missing)fs::rename(parent,work/"held-parent");
            else if(collision)mail::makeFolder(parent/"Virtual");
            else{
                auto path=parent;
                while((path/extra.name).native().size()<PATH_MAX)path/=extra.name;
                fs::create_directories(path);
                extra.dir=::open(path.c_str(),O_DIRECTORY|O_CLOEXEC|O_NOFOLLOW);
                extra.created=extra.dir>=0&&!::mkdirat(extra.dir,extra.name.c_str(),0700);
                expect(extra.created,"列挙失敗用の合成ディレクトリ");
            }
            driver.stage="選択後に保存先を再検証";
            bool observed=false;
            try{probe.selectedAccount->folders();}
            catch(const fs::filesystem_error& error){observed=!missing&&!collision&&error.code()==std::errc::filename_too_long;}
            catch(const gg::registry::Error&){throw;}
            catch(const std::runtime_error& error){observed=(missing||collision)&&std::string_view(error.what())=="Invalid mail directory";}
            expect(observed&&!probe.selectedAccount->writable(),"フォルダの検証失敗を特定し書込み拒否");
            {
                bool reentered=false;
                QObject receiver;
                const auto connection=connect(probe.ui.statusbar,&QStatusBar::messageChanged,&receiver,[&]() noexcept {
                    if(reentered||driver.first||!probe.invalidatingSelection)return;
                    reentered=true;
                    try{probe.newDraft();}catch(...){driver.record("選択解除通知からの再入");}
                });
                expect(bool(connection),"選択解除通知の接続");
                driver.drive(&probe,"新規草稿を拒否",[&]{click(probe.ui.compose,"新規草稿");});
                expect(reentered&&!probe.editingDraft&&!probe.invalidatingSelection,"解除通知からの再入を拒否し状態復旧");
            }
            expect(probe.blockedActions(driver)&&!probe.selectedReference&&
                   probe.ui.statusbar->currentMessage()==tr("選択していた保存先が変更されました。一覧で保存先を選び直してください。")&&
                   fs::is_empty(local/"草稿")&&snapshot(target.base)==metadata&&snapshot(other)==independent,
                   "通知・選択解除・未確認先と正常先に書込みなし");
            expect(probe.selectByInput(other/"草稿")&&probe.inboxReady()&&probe.ui.body->toPlainText().contains("Other synthetic draft"),
                   "正常先の閲覧と草稿操作を維持");
            probe.driveDraft(driver,[&](Dialog dialog){finishDraft(dialog,"draftCancel");});
            driver.stage="元の実体を復旧・再選択";
            if(missing)fs::rename(work/"held-parent",parent);
            else if(collision)expect(fs::remove(parent/"Virtual"),"合成した衝突名を解消");
            else{
                expect(!::unlinkat(extra.dir,extra.name.c_str(),AT_REMOVEDIR),"列挙障害を解消");
                extra.created=false;
                fs::remove_all(parent/extra.name);
            }
            probe.pressReload(false);
            expect(probe.selectedAccount&&probe.selectedAccount->account==other,"復旧先へ自動切替しない");
            expect(probe.selectByInput(local/"受信")&&probe.inboxReady(),"明示再選択後の受信1通・本文・草稿操作");
            probe.driveDraft(driver,[&](Dialog dialog){finishDraft(dialog,"draftCancel");});
            expect(snapshot(local)==original&&snapshot(target.base)==metadata&&snapshot(other)==independent,"原本と他の保存先を保持");
        }
    }
    bool checkHistory(const QString& code){
        UiDriver driver(code);
        driver.scenario="history";
        return driver.run([&]{
            driver.stage="履歴画面の識別対照";
            {
                QDialog body(this),other(this);
                body.setObjectName("historyDialog");
                other.setObjectName("historyDialog");
                QDialog wait(&body),wrongParent(this);
                QMessageBox wrongClass(&body);
                for(auto* d:{&wait,&wrongParent,static_cast<QDialog*>(&wrongClass)}){
                    d->setObjectName("historyInitialWait");
                    d->setProperty("ggWorkerWait",true);
                    d->setWindowModality(Qt::ApplicationModal);
                }
                UiDriver::Watch watch{UiDriver::View::History,this,{}};
                UiDriver::Watch foreign{UiDriver::View::History,&other,{}};
                UiDriver::Watch draft{UiDriver::View::Draft,this,{}};
                expect(watch.historyBody(&body)&&!watch.historyBody(&wait),"待機未観測でも本体を識別");
                expect(!watch.initialWait(&wrongParent,0)&&!watch.initialWait(&wrongClass,0)&&
                       !foreign.initialWait(&wait,0)&&!draft.initialWait(&wait,0)&&!watch.initialWait(&wait,1),
                       "親・種別・対象ウィンドウ・操作・段階の異なる画面を除外");
                expect(watch.initialWait(&wait,0)&&watch.initialWait(&wait,0)&&
                       watch.historyBody(&body)&&!watch.historyBody(&other),"待機の反復と同じ履歴本体");
                wait.setProperty("ggWorkerWait",false);
                expect(!watch.initialWait(&wait,0),"同名の通常画面を除外");
                wait.setProperty("ggWorkerWait",true);
                wait.setObjectName("unrelated");
                expect(!watch.initialWait(&wait,0),"別の待機画面を除外");
            }
            driver.drive(this,"履歴画面",[&]{
                auto* history=findChild<QAction*>("storageHistory");
                expect(history&&history->isEnabled(),"保存先と履歴の操作");
                history->trigger();
            },[&](Dialog dialog,int){
                expect(dialog->objectName()=="historyDialog","履歴画面");
                auto table=child<QTableWidget>(dialog,"historyTable");
                expect(table->rowCount()>0,"履歴あり");
                expect(table->selectedItems().empty(),"履歴未選択");
                QKeyEvent key(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
                QApplication::sendEvent(dialog,&key);
                expect(dialog&&!dialog->isVisible()&&dialog->result()==QDialog::Rejected,"Escで履歴画面を終了");
            },1,UiDriver::View::History);
            expect(compose&&compose->isEnabled(),"履歴を閉じた後に草稿操作可能");
            checkDraftTarget(driver);
        });
    }
    bool checkResources(const QString& code,int limit,rlim_t expectedHard) {
        UiDriver driver(code);
        driver.scenario=QString("fd-%1").arg(limit);
        return driver.run([&]{expect(checkResourceSteps(driver,limit,expectedHard),"FD上限・消費・保存先保護");});
    }
    bool checkResourceSteps(UiDriver& driver,int limit,rlim_t expectedHard) {
        driver.stage="FD上限";
        auto countFd=[]()->int {DIR* d=::opendir("/proc/self/fd");if(!d)return -1;int n=0;
            while(const auto* item=::readdir(d))if(std::string_view(item->d_name)!="."&&std::string_view(item->d_name)!="..")++n;
            ::closedir(d);return n;};
        struct rlimit effective{};if(::getrlimit(RLIMIT_NOFILE,&effective)||effective.rlim_cur!=rlim_t(limit)||effective.rlim_max!=expectedHard)return false;
        driver.stage="FD一覧";pressReload(false);
        if(selections.size()!=40||ui.folders->topLevelItemCount()!=40)return false;
        const auto normalCount=selections.size();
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
            expect(bool(selectedAccount),"移行先を選択");
            driver.drive(this,"移行画面",[&]{gg::migrate(this,*selectedAccount,{"受信"},display(source));},
                [&](Dialog dialog,int){
                    observe();
                    auto choices=child<QComboBox>(dialog,"targetAccount");
                    migrationCount=choices->count()-1;std::set<QString> names;
                    for(int n=1;n<choices->count();++n)names.insert(choices->itemText(n));
                    expect(migrationCount==expected&&names.size()==std::size_t(expected),"移行先の件数と重複なし");
                    if(expected==39)expect(!names.contains("Local")&&!names.contains("retained"),"隔離先を移行対象外にする");
                    auto* box=dialog->findChild<QDialogButtonBox*>();
                    expect(box!=nullptr,"移行画面のボタン");
                    click(box->button(QDialogButtonBox::Cancel),"移行取消");
                },1,UiDriver::View::Migration);
            return true;
        };
        auto cancelDraft=[&]{
            driveDraft(driver,[&](Dialog dialog){observe();finishDraft(dialog,"draftCancel");});
        };
        driver.stage="FD移行先";if(!selectByInput(root/"Local/草稿")||!cancelMigration())return false;
        const int normalMigrationCount=migrationCount;
        // Warm up Qt's worker and dialog infrastructure before leak accounting.
        cancelDraft();
        driver.stage="FD反復";const int before=observe();int after=before;
        for(int n=0;n<10;++n){
            pressReload(n%2);if(selections.size()!=40)return false;
            const auto chosen=n%2?root/"Local/草稿":root/"Mailbox9/草稿";
            if(!selectByInput(chosen,n%2))return false;
            cancelDraft();
            if(!cancelMigration())return false;after=observe();if(after>before)return false;
        }
        driver.stage="FD草稿保存";int saved=0;
        for(const auto& a:{root/"Local",root/"Mailbox9"}){
            if(!selectByInput(a/"草稿"))return false;
            driveDraft(driver,[&](Dialog dialog){
                observe();
                child<QLineEdit>(dialog,"draftSubject")->setText("FD synthetic draft");
                child<QPlainTextEdit>(dialog,"draftBody")->setPlainText("FD readback");
                finishDraft(dialog,"draftSave");
            });
            const auto files=mail::children(a/"草稿",false);int matches=0;
            for(const auto& file:files)if(mail::readDraft(file).subject=="FD synthetic draft"&&mail::readDraft(file).body=="FD readback")++matches;
            if(matches!=1)return false;++saved;
        }
        driver.stage="FD同一性検査";for(const auto& [account,expected]:untouched){
            gg::Account current(expected.first,locator);
            if(snapshot(account)!=expected.second||snapshot(current.base)!=metadata.at(account))return false;
        }
        // A value captured by the list cannot silently adopt a later entity.
        const auto other=root/"Mailbox39",held=root.parent_path()/"fd-held";
        fs::rename(other,held);mail::makeFolder(other);for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(other/name);
        if(selectByInput(other/"草稿")&&compose->isEnabled())return false;
        for(bool key:{true,true,false,false}){pressReload(key);if(!blockedActions(driver))return false;}
        fs::remove_all(other);fs::rename(held,other);pressReload(false);if(!blockedActions(driver))return false;
        if(!selectByInput(root/"Local/草稿"))return false;
        // R1 remains enforced after reducing the list's descriptor lifetime.
        const auto draft=root/"Local/草稿",heldDraft=root.parent_path()/"fd-draft-held";
        fs::rename(draft,heldDraft);fs::create_directory(draft);
        mail::Message m;m.subject="Must reject";m.body="Must reject";bool rejected=false;
        try{selectedAccount->createDraft(m);}catch(const gg::registry::Error& e){rejected=e.code==gg::registry::Code::Reconfirm;}
        if(!rejected||!mail::children(draft,false).empty()||mail::children(heldDraft,false).size()!=2)return false;
        fs::remove(draft);fs::rename(heldDraft,draft);
        // Resource exhaustion must be a temporary, explained selection failure.
        for(bool startDraft:{false,true}){
            driver.stage=startDraft?"FD不足時の草稿開始":"FD不足時の選択";
            {
                struct Occupied {
                    std::vector<int> descriptors;
                    ~Occupied(){for(int fd:descriptors)::close(fd);}
                } occupied;
                occupied.descriptors.reserve(limit);
                for(;;){const int fd=::open("/dev/null",O_RDONLY|O_CLOEXEC);if(fd<0)break;occupied.descriptors.push_back(fd);}
                expect(errno==EMFILE,"プロセスのFD上限に到達");
                if(startDraft)driver.drive(this,"FD不足時の草稿開始拒否",[&]{click(ui.compose,"草稿開始");});
                else selectByInput(root/"Mailbox1/草稿");
                expect(!compose->isEnabled()&&ui.statusbar->currentMessage()==tr("利用できるファイル数が不足しています。他の処理を閉じて再試行してください。"),
                       "保存先変更と区別した資源不足通知");
            }
            pressReload(false);
            expect(selections.size()==40&&selectByInput(root/"Local/草稿")&&compose->isEnabled()&&mail::children(draft,false).size()==2,
                   "FD復旧後の再選択・追加保存なし");
        }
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
            if(resourceTestLimit&&!w.checkResources(code,resourceTestLimit,resourceTestHard))return 4;
            if(!resourceTestLimit&&!w.checkHistory(code))return 4;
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
