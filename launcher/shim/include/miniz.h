// The burner inflates zip members with the ROM's miniz (tinfl). Apps cannot call the ROM; LovyanGFX's copy
// of miniz has the same inflater with an lgfx_ prefix on its types and functions (the constants keep their names).
#pragma once
#include "lgfx/utility/lgfx_miniz.h"
#define tinfl_decompressor lgfx_tinfl_decompressor
#define tinfl_status lgfx_tinfl_status
#define tinfl_init lgfx_tinfl_init
#define tinfl_decompress lgfx_tinfl_decompress
