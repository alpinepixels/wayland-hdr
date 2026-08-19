#include "LibPlaceboUtils.h"

namespace KODI::VIDEO::LIBPLACEBO
{

pl_color_system AvToPlColorSystem(AVColorSpace space)
{
  switch (space)
  {
    case AVCOL_SPC_BT470BG:
    case AVCOL_SPC_SMPTE170M:
      return PL_COLOR_SYSTEM_BT_601;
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
    case AVCOL_PRI_SMPTE170M:
      return PL_COLOR_PRIM_BT_601_525;
    case AVCOL_PRI_BT470BG:
      return PL_COLOR_PRIM_BT_601_625;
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

bool MapAvDoviMetadata(pl_color_space& color,
                       pl_color_repr& repr,
                       pl_dovi_metadata& dovi,
                       const AVDOVIMetadata& metadata)
{
  const AVDOVIRpuDataHeader* header = av_dovi_get_header(&metadata);
  const AVDOVIColorMetadata* doviColor = av_dovi_get_color(&metadata);

  if (!header || !doviColor || !header->disable_residual_flag)
    return false;

  repr.dovi = &dovi;
  repr.sys = PL_COLOR_SYSTEM_DOLBYVISION;
  color.primaries = PL_COLOR_PRIM_BT_2020;
  color.transfer = PL_COLOR_TRC_PQ;
  color.hdr.min_luma = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, doviColor->source_min_pq / 4095.0f);
  color.hdr.max_luma = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, doviColor->source_max_pq / 4095.0f);

  return true;
}

}
