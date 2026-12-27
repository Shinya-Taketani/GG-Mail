#include "migration.hpp"
namespace gg {
namespace {
Obj comparable(Obj o){
    for(auto field:{"id","line","sourceKey","slot"})o.remove(field);
    return o;
}
}
Migration::Migration(const Obj& book,const Source& from,const Import& parsed):
    original(book),source(hash(from.account.toUtf8())),checksum(hash(from.bytes)),
    encoding(parsed.encoding),raw(from.bytes) {
    mail::ensure(!parsed.ambiguous && parsed.error.isEmpty() && from.error.isEmpty() &&
                 !from.bytes.isEmpty() && !parsed.rules.isEmpty());
    auto record=book["imports"].toObject()[source].toObject();
    auto old=record["base"].toArray();
    Arr local;
    
    for(auto v:book["rules"].toArray()){
        if(v.toObject()["sourceKey"]==source){
            local.append(v);
        }
    }
    identical=record["checksum"]==checksum && record["encoding"]==encoding;
    for(int n=0;n<std::max({local.size(),old.size(),parsed.rules.size()});++n){
        Diff d{old.at(n).toObject(),local.at(n).toObject(),parsed.rules.at(n).toObject()};
        auto a=comparable(d.old),b=comparable(d.local),c=comparable(d.incoming);
        // A deletion or divergent edit requires a visible choice. The same source
        // is a no-op, including locally edited, moved or deleted rules.
        if(b==c || a==c) d.choice=2;
        else if(a==b && !c.isEmpty())d.choice=1;
        rows<<d;
    }
}
Obj Migration::candidate() const{
    mail::ensure(!identical);
    Obj data=original,imports=data["imports"].toObject();
    Arr out,base,decisions;
    // Preserve local rules interleaved with imported rules. Updating an import
    // must not silently shift unrelated rules above or below its old slots.
    const Arr current=original["rules"].toArray();
    qsizetype pos=0;
    for(auto& d:rows){
        mail::ensure(d.choice==1||d.choice==2);
        if(!d.incoming.isEmpty())base.append(d.incoming);
        decisions.append(d.choice);
        while(pos<current.size() && current.at(pos).toObject()["sourceKey"]!=source)
            out.append(current.at(pos++));
        if(pos<current.size())++pos;
        auto r=d.choice==1?d.incoming:d.local;
        if(r.isEmpty())continue;
        r["sourceKey"]=source;
        out.append(r);
    }
    while(pos<current.size())out.append(current.at(pos++));
    imports[source]=Obj{{"base",base},{"checksum",checksum},{"encoding",encoding},
                        {"rawBase64",QString::fromLatin1(raw.toBase64())},{"decisions",decisions}};
    data["imports"]=imports;data["rules"]=out;
    data["autoIn"]=false;data["autoOut"]=false;
    data.remove("bindings");
    return data;
}
}
