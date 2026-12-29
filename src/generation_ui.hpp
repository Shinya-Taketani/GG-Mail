#pragma once
#include "filestore.hpp"
class QWidget;
namespace gg {
bool setupStorage(QWidget*,const fs::path& suggested,const fs::path& config,fs::path& selected);
void storageHistory(QWidget*,const std::shared_ptr<registry::StorageLocator>&,const std::shared_ptr<Account>&);
}
