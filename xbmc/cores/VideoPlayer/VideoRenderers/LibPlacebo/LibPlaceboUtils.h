#pragma once

extern "C" {
#include <libavutil/dovi_meta.h>
#include <libavutil/pixfmt.h>
}

#include <libplacebo/colorspace.h>

namespace KODI::VIDEO::LIBPLACEBO
{
pl_color_system AvToPlColorSystem(AVColorSpace space);
pl_color_primaries AvToPlPrimaries(AVColorPrimaries primaries);
pl_color_transfer AvToPlTransfer(AVColorTransferCharacteristic transfer);

bool MapAvDoviMetadata(struct pl_color_space& color,
                       struct pl_color_repr& repr,
                       struct pl_dovi_metadata& dovi,
                       const AVDOVIMetadata& metadata);
}

namespace KODI::VIDEO::LIBPLACEBO
{
pl_color_system AvToPlColorSystem(AVColorSpace space);
pl_color_primaries AvToPlPrimaries(AVColorPrimaries primaries);
pl_color_transfer AvToPlTransfer(AVColorTransferCharacteristic transfer);
}
