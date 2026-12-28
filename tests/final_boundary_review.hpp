#pragma once
#include "atomic_registry_review.hpp"
#include <functional>

namespace final_boundary_probe {
inline std::function<void(int,const char*,int,const char*)> intervene;
inline std::string fdPath(int fd){
    char name[64],target[4096];::snprintf(name,sizeof name,"/proc/self/fd/%d",fd);
    const auto n=::readlink(name,target,sizeof target);atomic_draft_review::check(n>0);return {target,std::size_t(n)};
}
inline bool sameIdentity(const struct stat& left,const struct stat& right){return left.st_dev==right.st_dev&&left.st_ino==right.st_ino;}
inline void regularPrivate(const struct stat& value){
    atomic_draft_review::check(S_ISREG(value.st_mode)&&value.st_uid==::geteuid()&&value.st_nlink==1&&!(value.st_mode&0077));
}
inline void run(){
    using namespace atomic_draft_review;using namespace gg;
    int cases=0,wrong=0,deleted=0,lost=0,success=0,properSuccess=0,wrongSuccess=0,uncertain=0,interrupted=0;
    int finalOwn=0,finalOld=0,finalForeign=0,retainedSources=0,retainedTargets=0,temporaryOwn=0,temporaryForeign=0;
    for(bool registryPath:{false,true})for(int actor=0;actor<3;++actor)for(bool same:{false,true})for(bool stop:{false,true}){
        Fixture f;const auto root=f.root/"mail";mail::initialize(root);
        auto locator=std::make_shared<registry::StorageLocator>(root,f.root/"config/gg-mail");Account a(root/"Local",locator);
        fs::path final;std::unique_ptr<registry::io::Directory> dir;QByteArray old;
        if(registryPath){
            dir=std::make_unique<registry::io::Directory>(f.folder,false,true);final=f.folder/"sample.json";
            old="{\"format\":1}\n";put(final,old.toStdString());
        }else{
            a.createFolder("受信/Initial");final=a.base/"folders.json";old=QByteArray::fromStdString(bytes(final));
        }
        struct stat original{};check(!::lstat(final.c_str(),&original));regularPrivate(original);
        int hits=0,outcome=0;fs::path foreign;std::string foreignBytes,stagedBytes;struct stat staged{},foreignStat{};
        intervene=[&](int from,const char* source,int to,const char* destination){
            if(fdPath(to)!=final.parent_path()||destination!=final.filename().native())return;
            ++hits;check(hits==1);check(!::fstatat(from,source,&staged,AT_SYMLINK_NOFOLLOW));regularPrivate(staged);
            const auto src=fs::path(fdPath(from))/source;stagedBytes=bytes(src);
            if(actor){
                foreign=actor==1?src:final;
                foreignBytes=same?bytes(foreign):registryPath?"{\"format\":77}\n":
                    QJsonDocument(Obj{{"受信/Foreign",uuid()}}).toJson(QJsonDocument::Compact).toStdString();
                fs::rename(foreign,f.root/(actor==1?"retained-source":"retained-target"));put(foreign,foreignBytes);
                check(!::lstat(foreign.c_str(),&foreignStat));regularPrivate(foreignStat);
            }
            if(stop)throw registry::Error(registry::Code::Interrupted);
        };
        try{
            if(registryPath)dir->write("sample.json",{{"format",2}},old);else a.createFolder("受信/New");
            outcome=1;++success;
        }catch(const registry::Error& error){
            if(error.code==registry::Code::Uncertain){outcome=3;++uncertain;}
            else{check(error.code==registry::Code::Interrupted);outcome=2;++interrupted;}
        }
        intervene={};check(hits==1);
        struct stat now{};check(!::lstat(final.c_str(),&now));regularPrivate(now);
        const bool wrongCommit=actor==1&&!stop&&now.st_ino!=staged.st_ino;
        const bool foreignDeleted=actor==2&&!stop&&now.st_ino!=foreignStat.st_ino;
        const bool foreignLost=foreignDeleted;
        wrong+=wrongCommit;deleted+=foreignDeleted;lost+=foreignLost;
        if(stop){check(bytes(final)==(actor==2?foreignBytes:old.toStdString()));if(actor==1)check(bytes(foreign)==foreignBytes);}
        else if(actor==1)check(outcome==3&&bytes(final)==foreignBytes);else check(outcome==1);
        if(registryPath)check(registry::strictObject(QByteArray::fromStdString(bytes(final))).contains("format"));else check(!a.folders().isEmpty());
        const bool ownFinal=sameIdentity(now,staged),oldFinal=sameIdentity(now,original),foreignFinal=actor&&sameIdentity(now,foreignStat);
        check(int(ownFinal)+int(oldFinal)+int(foreignFinal)==1);
        check(stop?(actor==2?foreignFinal:oldFinal):(actor==1?foreignFinal:ownFinal));
        check(bytes(final)==(ownFinal?stagedBytes:oldFinal?old.toStdString():foreignBytes));
        finalOwn+=ownFinal;finalOld+=oldFinal;finalForeign+=foreignFinal;
        int sourceRetained=0,targetRetained=0,tmpOwn=0,tmpForeign=0;
        for(const auto name:{"retained-source","retained-target"}){
            const auto path=f.root/name;struct stat retained{};
            if(::lstat(path.c_str(),&retained)){check(errno==ENOENT);continue;}
            regularPrivate(retained);
            if(std::string_view(name)=="retained-source"){
                check(actor==1&&sameIdentity(retained,staged)&&bytes(path)==stagedBytes);++sourceRetained;
            }else{
                check(actor==2&&sameIdentity(retained,original)&&bytes(path)==old.toStdString());++targetRetained;
            }
        }
        for(const auto& entry:fs::recursive_directory_iterator(f.root))if(entry.path().extension()==".tmp"){
            struct stat temporary{};check(!::lstat(entry.path().c_str(),&temporary));regularPrivate(temporary);
            if(sameIdentity(temporary,staged)){check(stop&&actor!=1&&bytes(entry.path())==stagedBytes);++tmpOwn;}
            else{check(stop&&actor==1&&sameIdentity(temporary,foreignStat)&&bytes(entry.path())==foreignBytes);++tmpForeign;}
        }
        check(sourceRetained==(actor==1)&&targetRetained==(actor==2));
        check(tmpOwn+tmpForeign==int(stop));
        retainedSources+=sourceRetained;retainedTargets+=targetRetained;temporaryOwn+=tmpOwn;temporaryForeign+=tmpForeign;
        if(outcome==1){if(actor==0)++properSuccess;else{check(actor==2&&foreignLost);++wrongSuccess;}}
        ++cases;
        std::cout<<"F3-final path="<<(registryPath?"registry":"filestore")<<" actor="<<actor<<" same="<<same<<" stop="<<stop
            <<" hit="<<hits<<" outcome="<<outcome<<" wrong-commit="<<wrongCommit<<" foreign-deleted="<<foreignDeleted
            <<" foreign-lost="<<foreignLost<<" final="<<(ownFinal?"own":oldFinal?"old":"foreign")
            <<" final-regular=1 retained-source-regular="<<sourceRetained<<" retained-target-regular="<<targetRetained
            <<" temporary-own-regular="<<tmpOwn<<" temporary-foreign-regular="<<tmpForeign<<'\n';
    }
    std::cout<<"F3-final KNOWN-LIMIT cases="<<cases<<" returned-success="<<success<<" proper-success="<<properSuccess
        <<" wrong-success="<<wrongSuccess<<" uncertain="<<uncertain<<" interrupted="<<interrupted<<" wrong-commit="<<wrong
        <<" foreign-deleted="<<deleted<<" foreign-lost="<<lost<<" final-own="<<finalOwn<<" final-old="<<finalOld
        <<" final-foreign="<<finalForeign<<" retained-source-regular="<<retainedSources<<" retained-target-regular="<<retainedTargets
        <<" temporary-own-regular="<<temporaryOwn<<" temporary-foreign-regular="<<temporaryForeign<<'\n';
    check(cases==24&&wrong==4&&deleted==4&&lost==4&&success==8&&uncertain==4&&interrupted==12);
    check(properSuccess==4&&wrongSuccess==4&&finalOwn==8&&finalOld==8&&finalForeign==8&&retainedSources==8&&retainedTargets==8&&temporaryOwn==8&&temporaryForeign==4);
}
}
extern "C" int __real_renameat(int,const char*,int,const char*);
extern "C" int __wrap_renameat(int olddir,const char* oldname,int newdir,const char* newname){
    if(final_boundary_probe::intervene)final_boundary_probe::intervene(olddir,oldname,newdir,newname);
    return __real_renameat(olddir,oldname,newdir,newname);
}
