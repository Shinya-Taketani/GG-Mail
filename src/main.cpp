#include "filterui.hpp"
#include <QMouseEvent>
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
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <QTranslator>
#include <QTimer>

#include <iostream>
#include <map>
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

class Window final : public QMainWindow {
    Q_OBJECT
    Ui::MainWindow ui;
    fs::path root;
    std::shared_ptr<gg::registry::StorageLocator> locator;
    std::function<QDateTime()> now;
    std::vector<mail::Folder> directories;
    std::map<fs::path,std::shared_ptr<gg::Account>> selections;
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
    void filterAction(Operation op,const QString& dest={}) {
        if(folder<0)return;
        try {
            const auto f=directories.at(folder);
            const auto selected=selections.at(f.account);auto& account=*selected;
            gg::Query query{display(f.path.lexically_relative(f.account))};
            const bool writable=account.writable();
            if(!writable && op!=Operation::Preview) return;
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
            reload();
        } catch(...) {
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
    void load(QTreeWidgetItem *item, const fs::path& selected = {}) {
        folder = -1;
        batch = {};
        records.clear();
        compose->setEnabled(false);
        ui.compose->setEnabled(false);
        if (item && item->data(0,Qt::UserRole).isValid()) {
            try {
                folder = item->data(0, Qt::UserRole).toInt();
                const auto& f=directories.at(folder);
                int errors=0;
                const auto selected=selections.at(f.account);
                records=selected->rows({display(f.path.lexically_relative(f.account))},errors);
                batch.errors=errors;
                const bool writable = selected->writable();
                compose->setEnabled(writable);
                ui.compose->setEnabled(writable);
            } catch (...) { ++batch.errors; }
        }
        rows(selected);
    }
    void refresh(const fs::path& target = {}, const fs::path& selected = {}) {
        auto chosen = target;
        if (chosen.empty() && folder >= 0) chosen = directories.at(folder).path;
        std::optional<gg::registry::Mailbox> previousSelection;
        if(folder>=0) {
            const auto found=selections.find(directories.at(folder).account);
            if(found!=selections.end())previousSelection=found->second->storage;
        }
        QSignalBlocker blocker(ui.folders);
        ui.folders->clear();
        QTreeWidgetItem *first = nullptr, *focus = nullptr;
        std::map<fs::path, QTreeWidgetItem*> nodes;
        directories.clear();
        selections.clear();
        int reviewCount=0,failedCount=0;
        for(const auto& box:locator->list()){
            const auto& a=box.account;
            if(box.needsReview){++reviewCount;continue;}
            try {
                auto account=std::make_shared<gg::Account>(a,locator);
                const auto names=account->folders().keys();
                selections.emplace(a,std::move(account));
                for(const auto& top:mail::topNames)
                    for(const auto& name:names)
                        if(name==text(top)||name.startsWith(text(top)+"/"))
                            directories.push_back({a,a/name.toStdString()});
            }catch(const gg::registry::Error&){++reviewCount;}
            catch(const std::exception&){++failedCount;}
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
            const auto& current=selections.at(f.account)->storage;
            const bool sameSelection=!previousSelection||
                (current.token==previousSelection->token&&current.profileId==previousSelection->profileId&&
                 current.accountId==previousSelection->accountId);
            if (chosen == f.path&&sameSelection) focus = item;
        }
        if (!focus&&!previousSelection) focus = first;
        if (focus) {
            ui.folders->setCurrentItem(focus);
            ui.folders->scrollToItem(focus);
        }else {ui.folders->clearSelection();ui.folders->setCurrentItem(nullptr);}
        load(focus, selected);
        if (directories.empty()) ui.statusbar->showMessage(tr("表示できるメールフォルダがありません。"));
        if(reviewCount||failedCount)ui.statusbar->showMessage(tr("再確認が必要な保存先 %1 件、読込失敗 %2 件").arg(reviewCount).arg(failedCount));
        if(previousSelection&&!focus)ui.statusbar->showMessage(tr("選択していた保存先が変更されました。一覧で保存先を選び直してください。"));
    }
    void reload() {
        try { refresh(); }
        catch (...) { load(nullptr); ui.statusbar->showMessage(tr("フォルダを読み込めません。")); }
    }
    void newDraft() {
        if (folder < 0) return;
        auto account = directories.at(folder).account;
        const auto selected=selections.at(account);
        QDialog dialog(this);
        dialog.setWindowTitle(tr("新規草稿"));
        dialog.resize(650, 460);
        auto *form = new QFormLayout(&dialog);
        auto *from = new QLineEdit(&dialog);
        auto *to = new QLineEdit(&dialog);
        auto *subject = new QLineEdit(&dialog);
        auto *body = new QPlainTextEdit(&dialog);
        subject->setObjectName("draftSubject");
        body->setObjectName("draftBody");
        auto *attach = new QPushButton(tr("添付を選択（1件、10 MiBまで）"), &dialog);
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
            file = QFileDialog::getOpenFileName(&dialog, tr("添付ファイルの選択"));
            if (!file.isEmpty()) attach->setText(tr("添付を外す  %1").arg(QFileInfo(file).fileName()));
        });
        auto *buttons = new QDialogButtonBox(&dialog);
        auto *save = buttons->addButton(tr("草稿を保存"), QDialogButtonBox::AcceptRole);
        save->setObjectName("draftSave");
        buttons->addButton(tr("キャンセル"), QDialogButtonBox::RejectRole);
        form->addRow(buttons);
        fs::path result;
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        connect(save, &QPushButton::clicked, &dialog, [&] {
            mail::Message m;
            m.subject = subject->text().toStdString();
            m.from = from->text().trimmed().toStdString();
            m.to = to->text().trimmed().toStdString();
            m.body = body->toPlainText().toStdString();
            if (!file.isEmpty()) m.attachments.emplace_back(file.toStdString());
            try { result = selected->createDraft(m); dialog.accept(); }
            catch(const gg::registry::Error& error) {
                if(error.code==gg::registry::Code::Uncertain)save->setEnabled(false);
                QMessageBox::warning(&dialog,tr("保存できません"),
                    error.code==gg::registry::Code::Uncertain?
                        tr("保存結果を確認できません。入力内容を保持しています。重複保存を避けるため、一覧を再読み込みして確認してください。"):
                        tr("保存先が変更された可能性があります。入力内容を保持しています。一覧を再読み込みして保存先を確認してください。"));
            }
            catch (...) {
                QMessageBox::warning(&dialog, tr("保存できません"),
                    tr("アドレス、本文（1 MiBまで）、添付、フォルダの権限と空き容量を確認してください。"));
            }
        });
        if (dialog.exec() == QDialog::Accepted && !result.empty()) {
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
                       mail::managed(root) ? QString() : "  /  " + tr("読み取り専用")));
        fileMenu = menuBar()->addMenu(tr("ファイル"));
        compose = fileMenu->addAction(tr("新規草稿"));
        compose->setShortcut(QKeySequence::New);
        connect(compose, &QAction::triggered, this, &Window::newDraft);
        auto *quit = fileMenu->addAction(tr("終了"));
        quit->setShortcut(QKeySequence::Quit);
        connect(quit, &QAction::triggered, this, &QWidget::close);
        auto *view = menuBar()->addMenu(tr("表示"));
        auto *refreshAction = view->addAction(tr("再読み込み"));
        refreshAction->setShortcut(QKeySequence(Qt::Key_F5));
        connect(refreshAction, &QAction::triggered, this, &Window::reload);
        auto *find = view->addAction(tr("検索"));
        find->setShortcut(QKeySequence::Find);
        connect(find, &QAction::triggered, this, [this] { ui.search->setFocus(); });
        setupFilters();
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
        connect(ui.folders, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) { load(item); });
        connect(ui.search, &QLineEdit::textChanged, this, [this] { rows(); });
        connect(ui.messages, &QTableWidget::currentCellChanged, this, [this](int row) { preview(row); });
        if(sample) {
            mail::makeFolder(root/"Local"/"受信"/"Billing");
            sampleArrival(false,false);
        }
        refresh(sample ? root / "Local" / "草稿" : fs::path{});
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
        ui.search->clear();
        if (ui.messages->rowCount() != 1) return false;
        // Only called by --self-test with a disposable, synthetic mailbox.
        bool retainedInput=false;
        const auto held=root/"selected-review-held";
        QTimer::singleShot(0,this,[&] {
            auto *dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if(!dialog)return;
            auto *subject=dialog->findChild<QLineEdit*>("draftSubject");
            auto *body=dialog->findChild<QPlainTextEdit*>("draftBody");
            auto *save=dialog->findChild<QPushButton*>("draftSave");
            if(!subject||!body||!save){dialog->reject();return;}
            subject->setText("Retained synthetic input");body->setPlainText("Keep this input");
            fs::rename(root/"Local",held);mail::makeFolder(root/"Local");
            for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(root/"Local"/name);
            QTimer::singleShot(0,dialog,[&,dialog,subject,body] {
                auto *warning=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                retainedInput=warning&&subject->text()=="Retained synthetic input"&&body->toPlainText()=="Keep this input"&&
                    mail::children(held/"草稿",false).size()==1&&mail::children(root/"Local/草稿",false).empty();
                if(warning)warning->accept();
                dialog->reject();
            });
            save->click();
        });
        compose->trigger();
        reload();
        const bool changedSelectionBlocked=!compose->isEnabled()&&!ui.compose->isEnabled();
        if(fs::exists(held)) {fs::remove_all(root/"Local");fs::rename(held,root/"Local");}
        refresh(root/"Local/草稿");
        if(!retainedInput||!changedSelectionBlocked)return false;
        QTimer::singleShot(0, this, [] {
            auto *dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) { QApplication::exit(5); return; }
            auto *subject = dialog->findChild<QLineEdit*>("draftSubject");
            auto *body = dialog->findChild<QPlainTextEdit*>("draftBody");
            auto *save = dialog->findChild<QPushButton*>("draftSave");
            if (!subject || !body || !save) { dialog->reject(); return; }
            subject->setText("新規 / New / 新建");
            body->setPlainText("Test 123");
            save->click();
        });
        compose->trigger();
        return ui.messages->rowCount() == 2 && ui.body->toPlainText().contains("Test 123")
            && language("fr-FR") == "ja"
            && language("zh-Hans-CN") == "zh" && language("en_US") == "en";
    }
};

int main(int argc, char **argv) {
    ::umask(0077);
    QApplication app(argc, argv);
    QApplication::setApplicationName("GG-Mail");
    QApplication::setApplicationVersion(QStringLiteral(GG_MAIL_VERSION));
    QStringList args = app.arguments();
    args.removeFirst();
    bool test = args.removeAll("--self-test") > 0;
    bool sample = args.removeAll("--demo") > 0 || test;
    QString code = language(QLocale::system().uiLanguages().value(0));
    QString path = QDir::home().filePath("MailData");
    while (!args.isEmpty()) {
        const auto option = args.takeFirst();
        if (option == "--lang" && !args.isEmpty()) {
            code = args.takeFirst();
            if (code != "ja" && code != "en" && code != "zh") return 2;
        } else if (option == "--data-dir" && !args.isEmpty() && !sample) {
            path = QDir::cleanPath(args.takeFirst());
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
        mail::initialize(root);
        if (sample) {
            mail::Message m;
            m.from = "demo@example.org";
            m.to = "me@example.org";
            m.subject = QCoreApplication::translate("Window", "草稿の動作確認").toStdString();
            m.body = QCoreApplication::translate("Window", "このメールはデモ用です。終了するとデモ内の草稿は消えます。").toStdString()
                       + "\n\n日本語 / English / 中文";
            mail::createDraft(root, root / "Local", m);
        }
        gg::registry::IdSource ids=gg::registry::newId;
        std::function<QDateTime()> clock=[]{return QDateTime::currentDateTimeUtc();};
        if(sample){
            clock=[]{return QDateTime::fromSecsSinceEpoch(*mail::runtime::injectedTime()).toUTC();};
        }
        auto locator=std::make_shared<gg::registry::StorageLocator>(root,
            sample?fs::path(temp->filePath("config/gg-mail").toStdString()):fs::path{},std::move(ids));
        Window w(root, sample,locator,std::move(clock));
        w.show();
        if (test) {
            app.processEvents();
            if (!w.check(code)) return 4;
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
