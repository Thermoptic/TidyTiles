// TidyTiles: the PowerToys .resx/.rc localisation pipeline is replaced by plain
// compiled-in English strings. Add new UI strings to core/strings.h.
#pragma once
#include <string>
#include <core/strings.h>

#define GET_RESOURCE_STRING(resource_id) std::wstring(TidyStrings::resource_id)
#define GET_RESOURCE_STRING_FALLBACK(resource_id, fallback) std::wstring(TidyStrings::resource_id)
