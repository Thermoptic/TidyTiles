// TidyTiles version information.
#pragma once
#include <string>

#define TIDYTILES_VERSION_MAJOR 0
#define TIDYTILES_VERSION_MINOR 2
#define TIDYTILES_VERSION_PATCH 0
#define TIDYTILES_VERSION_STRING "0.2.0"

inline std::wstring get_product_version(bool = false)
{
    return L"" TIDYTILES_VERSION_STRING;
}
