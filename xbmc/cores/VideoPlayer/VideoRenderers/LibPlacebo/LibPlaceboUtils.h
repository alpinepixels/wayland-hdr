#pragma once

extern "C" {
#include <libavutil/pixfmt.h>
}

#include <libplacebo/colorspace.h>

namespace KODI::VIDEO::LIBPLACEBO
{
pl_color_system AvToPlColorSystem(AVColorSpace space);
pl_color_primaries AvToPlPrimaries(AVColorPrimaries primaries);
pl_color_transfer AvToPlTransfer(AVColorTransferCharacteristic transfer);
}
