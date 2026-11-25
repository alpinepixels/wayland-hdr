#include "../KWinEdidDigest.h"

#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

using namespace KODI::WINDOWING::WAYLAND;

int main()
{
  assert(KWinSha256({}) ==
         "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  // A valid-size synthetic EDID with its required header, encoded as base64.
  std::vector<std::uint8_t> edid(128, 0);
  edid[0] = 0x00;
  for (int i = 1; i <= 6; ++i)
    edid[i] = 0xff;
  edid[7] = 0x00;
  constexpr char alphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string encoded;
  for (std::size_t i = 0; i < edid.size(); i += 3)
  {
    const auto x = (std::uint32_t(edid[i]) << 16) |
                   (i+1 < edid.size() ? std::uint32_t(edid[i+1]) << 8 : 0) |
                   (i+2 < edid.size() ? std::uint32_t(edid[i+2]) : 0);
    encoded.push_back(alphabet[(x >> 18) & 63]);
    encoded.push_back(alphabet[(x >> 12) & 63]);
    encoded.push_back(i+1 < edid.size() ? alphabet[(x >> 6) & 63] : '=');
    encoded.push_back(i+2 < edid.size() ? alphabet[x & 63] : '=');
  }
  assert(DecodeKWinEdid(encoded) == edid);
  assert(KWinSha256(DecodeKWinEdid(encoded)) == KWinSha256(edid));
  assert(DecodeKWinEdid("invalid").empty());
  encoded.back() = 'X';
  assert(DecodeKWinEdid(encoded).empty());
}
