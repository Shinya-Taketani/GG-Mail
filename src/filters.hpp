#pragma once
#include "types.hpp"
#include "application/runtime_sources.hpp"
#include <QJsonObject>
#include <QJsonArray>
#include <QStringList>
#include <QUuid>
#include <QCoreApplication>
#include <functional>
class QWidget;

// All paths in rules are account-relative, using '/' separators.
// Conditions: {"all":[...]}, {"any":[...]} or leaf {"field":..., "op":..., "value":...,
// "case":false}; optional "not":true on any node.
// field: from,reply-to,to,cc,bcc,subject,header (extra "name": "To:/Cc:"),body,
// bodyPlain (no quotes),attachment,extension,date (ISO),size,read,mark,color.
// op: contains,eq,starts,ends,regex,lt,gt,le,ge. value always string; boolean "1"/"0".
// actions array: {"type": move|copy|read|mark|color|memo, "value":string, "before":bool(copy only)}
// Rule: id, name, enabled(bool), direction(in|out|both), mode(manual|auto|both),
// condition(object), actions(array), next(bool), optional raw, line(int), error(string).
// error != "" is blocking even when disabled unless "excluded":true. No activation by skipping.
// Book: {"rules":[...],"autoIn":false,"autoOut":false} preserve extra fields on edits.
// State: {"folder":"受信/...", "read":bool, "mark":bool,"color":str,"memo":str}.
// Input state may have no read/mark/color flag if unknown.
namespace gg {
using Obj=QJsonObject;
using Arr=QJsonArray;
inline QString uuid(){
    if(const auto injected=mail::runtime::injectedId())return QString::fromStdString(*injected);
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}
struct Plan {
    Obj after;            // updated state (including folder); keep unchanged fields
    QList<Obj> copies;    // state incl destination folder
    QStringList hits;     // matching names
    QStringList reasons;  // trace
    QString hold;         // nonempty => no changes
};
QString validate(const Obj& rule, const QStringList& folders); // empty if valid
Plan evaluate(const mail::Message&,const Obj& state,const Obj& book,const QStringList& folders,
              bool outgoing,bool automatic,bool trace=true);
struct Source {
    QString account; // empty for single
    QByteArray bytes;
    QString error;   // missing etc
};
QList<Source> sources(const QString& path); // single filter.txt, directory or ZIP. throw on invalid.
struct Import {
    Arr rules;  // rule fields above plus "target" on action for raw relative target before resolution
    QString encoding, error;
    bool ambiguous=false;
};
Import parse(const QByteArray& bytes,const QStringList& folders,const QString& encoding={});
struct Editor {
    QString account;
    QStringList folders;
    std::function<void(QWidget*,const Obj&)> trial;
    std::function<bool(const QString&)> createFolder;
};
bool manage(QWidget*,Editor&,Obj& book,const mail::Message* seed=nullptr,const QString& destination={});
}
