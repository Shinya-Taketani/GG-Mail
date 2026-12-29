#pragma once
#include "filestore.hpp"
#include "generation_migration.hpp"
#include <QTemporaryDir>

namespace generation_fixture {
using namespace gg;
// Temporary P and I. No operation in these tests needs a real configuration.
struct Fixture {
    QTemporaryDir temporary;
    fs::path parent,root,config;
    Fixture() {
        mail::ensure(temporary.isValid());
        parent=temporary.path().toStdString();root=parent/"mail";config=parent/"gg-mail-v2";
        migration2::create(root,config);
    }
    fs::path profile() const {return root/".ggmail/profiles/default";}
    std::shared_ptr<registry::StorageLocator> locator(registry::Checkpoint hook={}) const {
        return std::make_shared<registry::StorageLocator>(root,config,registry::newId,std::move(hook));
    }
    Account account(registry::Checkpoint hook={}) const {return Account(root/"Local",locator(),std::move(hook));}
};
inline generation::Stream stream(const Account& a) {
    const auto p=a.storage.profileId;
    return {a.base/"meta",a.locator->config()/"profiles"/p.toStdString()/"checks",p,
        a.locator->installationId(),"box/"+pathString(a.base.filename())};
}
inline QByteArray bytes(const fs::path& path) {
    const auto value=mail::draft_detail::readFile(path,5*1024*1024);
    return QByteArray(value.data(),qsizetype(value.size()));
}
inline registry::Mailbox local(registry::StorageLocator& locator) {
    for(const auto& box:locator.list())if(box.legacyName==std::optional<std::string>("Local"))return box;
    throw std::runtime_error("synthetic Local missing");
}
template<class F> inline registry::Code rejected(F&& action) {
    try{action();}catch(const registry::Error& e){return e.code;}
    throw std::runtime_error("registry operation unexpectedly accepted");
}
// Include identity to detect an equal-byte replacement as well as an edit.
using Tree=std::map<std::string,std::pair<ino_t,QByteArray>>;
inline Tree tree(const fs::path& root) {
    Tree result;
    for(const auto& entry:fs::recursive_directory_iterator(root)) {
        struct stat st{};mail::ensure(!::lstat(entry.path().c_str(),&st));
        const auto relative=entry.path().lexically_relative(root).native();
        result[relative]={st.st_ino,entry.is_regular_file()?bytes(entry.path()):QByteArray("directory")};
    }
    return result;
}
}
