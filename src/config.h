#pragma once
#include "common.h"

namespace cfg {
AppConfig Load();
void Save(const AppConfig& c);
}
