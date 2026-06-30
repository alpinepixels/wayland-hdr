#include "LibPlaceboUtils.h"

namespace KODI::VIDEO::LIBPLACEBO
{

pl_color_system AvToPlColorSystem(AVColorSpace space)
{
  switch (space)
  {
    case AVCOL_SPC_BT709:
      return PL_COLOR_SYSTEM_BT_709;
    case AVCOL_SPC_BT2020_NCL:
      return PL_COLOR_SYSTEM_BT_2020_NC;
    case AVCOL_SPC_BT2020_CL:
      return PL_COLOR_SYSTEM_BT_2020_C;
    default:
      return PL_COLOR_SYSTEM_UNKNOWN;
  }
}

pl_color_primaries AvToPlPrimaries(AVColorPrimaries primaries)
{
  switch (primaries)
  {
    case AVCOL_PRI_BT709:
      return PL_COLOR_PRIM_BT_709;
    case AVCOL_PRI_BT2020:
      return PL_COLOR_PRIM_BT_2020;
    default:
      return PL_COLOR_PRIM_UNKNOWN;
  }
}

pl_color_transfer AvToPlTransfer(AVColorTransferCharacteristic transfer)
{
  switch (transfer)
  {
    case AVCOL_TRC_BT709:
    case AVCOL_TRC_SMPTE170M:
    case AVCOL_TRC_SMPTE240M:
      return PL_COLOR_TRC_BT_1886;
    case AVCOL_TRC_IEC61966_2_1:
      return PL_COLOR_TRC_SRGB;
    case AVCOL_TRC_SMPTE2084:
      return PL_COLOR_TRC_PQ;
    case AVCOL_TRC_ARIB_STD_B67:
      return PL_COLOR_TRC_HLG;
    default:
      return PL_COLOR_TRC_UNKNOWN;
  }
}

}
