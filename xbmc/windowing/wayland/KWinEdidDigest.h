#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{
// The KDE protocol supplies base64-encoded EDID. Decode it strictly before hashing;
// never treat a connector label or an unvalidated EDID string as physical identity.
inline std::vector<std::uint8_t> DecodeKWinEdid(std::string_view encoded)
{
  if (encoded.empty() || encoded.size() % 4 != 0 || encoded.size() > 65536)
    return {};
  std::vector<std::uint8_t> out;
  out.reserve(encoded.size() * 3 / 4);
  std::uint32_t bits = 0;
  unsigned available = 0;
  bool padding = false;
  unsigned padCount = 0;
  for (char c : encoded)
  {
    if (c == '=')
    {
      padding = true;
      ++padCount;
      if (padCount > 2)
        return {};
      continue;
    }
    if (padding)
      return {};
    int digit = -1;
    if (c >= 'A' && c <= 'Z') digit = c - 'A';
    else if (c >= 'a' && c <= 'z') digit = c - 'a' + 26;
    else if (c >= '0' && c <= '9') digit = c - '0' + 52;
    else if (c == '+') digit = 62;
    else if (c == '/') digit = 63;
    if (digit < 0)
      return {};
    bits = (bits << 6) | static_cast<std::uint32_t>(digit);
    available += 6;
    if (available >= 8)
    {
      available -= 8;
      out.push_back(static_cast<std::uint8_t>((bits >> available) & 255));
    }
  }
  if ((padCount == 0 && available != 0) ||
      (padCount == 1 && available != 2) || (padCount == 2 && available != 4))
    return {};
  if (available && (bits & ((1u << available) - 1u)))
    return {};
  if (out.size() < 128 || out.size() % 128 != 0)
    return {};
  constexpr std::array<std::uint8_t, 8> header{0, 255, 255, 255, 255, 255, 255, 0};
  for (std::size_t i = 0; i < header.size(); ++i)
    if (out[i] != header[i])
      return {};
  return out;
}

// Self-contained SHA-256 avoids adding a link-time crypto dependency to the
// Wayland windowing library for this diagnostic-only observer.
inline std::string KWinSha256(const std::vector<std::uint8_t>& message)
{
  constexpr std::array<std::uint32_t, 64> k{
      0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
      0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
      0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
      0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
      0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
      0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
      0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
      0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
  std::array<std::uint32_t, 8> h{0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                                 0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
  auto data = message;
  const std::uint64_t length = static_cast<std::uint64_t>(message.size()) * 8u;
  data.push_back(0x80);
  while (data.size() % 64 != 56)
    data.push_back(0);
  for (int i = 7; i >= 0; --i)
    data.push_back(static_cast<std::uint8_t>(length >> (i * 8)));
  const auto rotate = [](std::uint32_t v, unsigned n) { return (v >> n) | (v << (32 - n)); };
  for (std::size_t start = 0; start < data.size(); start += 64)
  {
    std::array<std::uint32_t, 64> w{};
    for (int j = 0; j < 16; ++j)
    {
      const auto i = start + 4 * j;
      w[j] = (std::uint32_t(data[i]) << 24) | (std::uint32_t(data[i+1]) << 16) |
             (std::uint32_t(data[i+2]) << 8) | std::uint32_t(data[i+3]);
    }
    for (int j = 16; j < 64; ++j)
    {
      const auto a = w[j-15], b = w[j-2];
      w[j] = w[j-16] + (rotate(a,7) ^ rotate(a,18) ^ (a >> 3)) +
             w[j-7] + (rotate(b,17) ^ rotate(b,19) ^ (b >> 10));
    }
    auto [a,b,c,d,e,f,g,z] = h;
    for (int j = 0; j < 64; ++j)
    {
      const auto t1 = z + (rotate(e,6) ^ rotate(e,11) ^ rotate(e,25)) +
                      ((e & f) ^ (~e & g)) + k[j] + w[j];
      const auto t2 = (rotate(a,2) ^ rotate(a,13) ^ rotate(a,22)) +
                      ((a & b) ^ (a & c) ^ (b & c));
      z=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;
    }
    h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;
    h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=z;
  }
  constexpr char hex[] = "0123456789abcdef";
  std::string output;
  output.reserve(64);
  for (auto value : h)
    for (int i = 7; i >= 0; --i)
      output.push_back(hex[(value >> (4*i)) & 15]);
  return output;
}
}
