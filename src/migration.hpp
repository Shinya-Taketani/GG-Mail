#pragma once
#include "filestore.hpp"
namespace gg {
// Three versions of an imported set. Index includes order; names need not be unique.
struct Diff {
    Obj old,local,incoming;
    int choice=0; // 0 = unresolved, 1 = take incoming, 2 = retain local
};
struct Migration {
    Obj original;
    QString source,checksum,encoding;
    QByteArray raw;
    QList<Diff> rows;
    bool identical=false;
    Migration(const Obj& book,const Source& from,const Import& parsed);
    Obj candidate() const;
};
}
