#pragma once
#include "filters.hpp"

namespace gg {
// Plain text, suitable for a read-only migration preview.
QString displayFolder(const QString& path);
QString ruleSummary(const Obj& rule);
}
