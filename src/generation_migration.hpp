#pragma once
#include "generation_store.hpp"
#include <map>
#include <memory>

namespace gg::migration2 {
namespace fs=std::filesystem;
enum class Format { Missing, Empty, Legacy, Preparing, Ready, Blocked };
Format detect(const fs::path& root);

struct Inventory {
    QJsonObject ready;
    // Keys are K for all legacy directories, even after registration, and A otherwise.
    std::map<QString,QJsonObject> origins;
    std::map<QString,QString> owners;
    std::map<QString,std::map<QString,QJsonObject>> rules;
};
Inventory inventory(const fs::path& root);

struct Evidence;
struct Plan {
    fs::path source,target,config;
    QString profileId,groupId;
    quint64 files=0,bytes=0,folders=0,messages=0,drafts=0,attachments=0,html=0,rules=0;
    quint64 states=0,undos=0,excluded=0;
    bool resume=false,restore=false;
    QStringList accounts;
    // Called without destination locks. Absence or rejection leaves the copy on hold.
    std::function<bool(const QStringList&)> confirmBindings;
    std::shared_ptr<const Evidence> evidence;
};

// source is empty for a new profile. config denotes X2, never X1.
// Legacy writers must be stopped, or the source must be a consistent snapshot.
Plan plan(const fs::path& source,const fs::path& target,const fs::path& config);
void execute(const Plan&,registry::Checkpoint hook={});
void verifyReady(const fs::path& root,const fs::path& config);
void create(const fs::path& target,const fs::path& config);
void backup(const fs::path& source,const fs::path& target,registry::Checkpoint hook={});
}
