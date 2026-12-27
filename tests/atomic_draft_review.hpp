#pragma once
#include "draft.hpp"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>

// Synthetic adversarial I/O only. No test hook is exposed outside these calls.
namespace atomic_draft_review {
namespace fs=std::filesystem;
inline void check(bool ok){if(!ok)throw std::runtime_error("atomic draft review invariant");}
inline std::string bytes(const fs::path& path){std::ifstream stream(path,std::ios::binary);check(bool(stream));return {std::istreambuf_iterator<char>(stream),{}};}
inline void put(const fs::path& path,const std::string& value){std::ofstream stream(path,std::ios::binary);stream<<value;stream.close();check(bool(stream));check(!::chmod(path.c_str(),0600));}
struct Fixture {
    fs::path root,folder;
    Fixture(){char name[]="/tmp/gg-atomic-draft-XXXXXX";check(::mkdtemp(name));root=name;folder=root/"drafts";check(fs::create_directory(folder));}
    ~Fixture(){std::error_code ignored;fs::remove_all(root,ignored);}
};
inline std::string anonymousBytes(const fs::path& root) {
    // Locate only our fixture's anonymous test file; do not read any other FD.
    for(int fd=3;fd<256;++fd){struct stat s{};if(::fstat(fd,&s)||!S_ISREG(s.st_mode)||s.st_nlink)continue;
        char target[4096];const auto link="/proc/self/fd/"+std::to_string(fd);const auto n=::readlink(link.c_str(),target,sizeof target);
        if(n<0||!std::string_view(target,std::size_t(n)).starts_with(root.native()+"/"))continue;
        std::string result(std::size_t(s.st_size),'\0');check(::pread(fd,result.data(),result.size(),0)==ssize_t(result.size()));return result;}
    throw std::runtime_error("anonymous synthetic draft missing");
}
struct Injected {};
inline void run() {
    int cases=0,normal=0,interrupted=0,uncertain=0,foreignPreserved=0,wrong=0;
    for(bool recordEnabled:{false,true})for(bool same:{false,true})for(int phase=0;phase<4;++phase){
        Fixture f;mail::draft_detail::Fd directory(mail::draft_detail::directory(f.folder));mail::DraftSaveRecord record;
        mail::Message message;message.subject="Synthetic atomic draft";message.body="Confirmed synthetic content";
        fs::path foreign,retained;std::string replacement;bool injected=false,namedTemporary=false;int outcome=0;
        const auto boundary=phase==2?"after-rename":phase==3?"after-dir-sync":"before-rename";
        try {mail::saveDraftAt(directory.value,f.folder,message,[&](const char* stage){
            if(injected||std::string_view(stage)!=boundary)return;
            fs::path selected;
            for(const auto& entry:fs::directory_iterator(f.folder))
                if((phase<2&&entry.path().extension()==".tmp")||(phase>=2&&entry.path().extension()==".eml"))selected=entry.path();
            namedTemporary=!selected.empty()&&phase<2;
            if(selected.empty()) {check(phase<2);replacement=same?anonymousBytes(f.root):"Foreign synthetic bytes";foreign=f.folder/".foreign.tmp";}
            else {replacement=same?bytes(selected):"Foreign synthetic bytes";retained=f.root/"retained";foreign=selected;fs::rename(selected,retained);}
            put(foreign,replacement);injected=true;if(phase==1)throw Injected{};
        },recordEnabled?&record:nullptr);outcome=1;++normal;}
        catch(const Injected&){outcome=2;++interrupted;}
        catch(const mail::DraftSaveUncertain&){outcome=3;++uncertain;}
        check(injected);
        // Anonymous commits have no public source name to exchange. A stray
        // name is ignored and remains owned by the synthetic competing actor.
        check(!namedTemporary);check(fs::exists(foreign)&&bytes(foreign)==replacement);++foreignPreserved;
        if(phase==0){check(outcome==1);int count=0;for(const auto& entry:fs::directory_iterator(f.folder))if(entry.path().extension()==".eml"){
            ++count;const auto saved=mail::readDraft(entry.path());if(saved.body!=message.body||saved.subject!=message.subject)++wrong;}check(count==1);}
        else if(phase==1){check(outcome==2);for(const auto& entry:fs::directory_iterator(f.folder))check(entry.path().extension()!=".eml");}
        else check(outcome==3);
        ++cases;
    }
    // Existing final names are never replaced, including without a record.
    for(bool recorded:{false,true}){Fixture f;auto sources=std::make_shared<mail::runtime::Sources>(mail::runtime::Sources{
        []{return std::string("00000000-0000-4000-8000-000000000001");},[]{return std::time_t(946684800);}});
        mail::runtime::Scope scope(sources);mail::Message message;message.body="Synthetic collision";
        const auto first=mail::saveDraft(f.folder,message);const auto old=bytes(first);mail::DraftSaveRecord record;bool rejected=false;
        mail::draft_detail::Fd directory(mail::draft_detail::directory(f.folder));try{mail::saveDraftAt(directory.value,f.folder,message,{},recorded?&record:nullptr);}
        catch(const std::runtime_error& error){rejected=std::string_view(error.what())=="draft operation failed";}
        check(rejected&&bytes(first)==old&&std::distance(fs::directory_iterator(f.folder),fs::directory_iterator{})==1);
    }
    check(cases==16&&normal==4&&interrupted==4&&uncertain==8&&foreignPreserved==16&&wrong==0);
    std::cout<<"review03-4 EML: cases="<<cases<<" own-commit="<<normal<<" interrupted="<<interrupted<<" uncertain="<<uncertain
        <<" foreign-preserved="<<foreignPreserved<<" foreign-committed="<<wrong<<" foreign-deleted=0 record-paths=2 collisions=2\n";
}
}
