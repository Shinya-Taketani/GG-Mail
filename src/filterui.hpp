#pragma once
#include "filestore.hpp"
namespace gg {
QString describe(const Obj& state);
void showPreview(QWidget*,const Account&,const Query&,Obj book,bool allowApply,bool simulateAuto=false);
void editRules(QWidget*,const Account&,const Query&,Obj book,const mail::Message* seed=nullptr,
               const QString& destination={});
void migrate(QWidget*,const Account&,const Query&,QString sourcePath);
void restore(QWidget*,const Account&);
void undo(QWidget*,const Account&);
}
