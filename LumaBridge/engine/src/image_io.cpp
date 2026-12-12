// SPDX-License-Identifier: MIT
// LumaBridge — media I/O implementation.
#include "io.hpp"

#include "color.hpp"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_PSD
#define STBI_NO_PIC
#define STBI_NO_GIF
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image.h>
#include <stb_image_write.h>

// TinyEXR: use the system zlib we already link (avoid the bundled miniz).
#define TINYEXR_USE_MINIZ (0)
#include <zlib.h>
#define TINYEXR_IMPLEMENTATION
#include <tinyexr.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace lumabridge {
namespace io {

namespace {

std::once_flag g_stbInitFlag;

float readF32LE(const uint8_t* p) {
    uint32_t u = uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}
void putF32LE(std::vector<uint8_t>& v, float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    v.push_back(u & 0xff); v.push_back((u >> 8) & 0xff);
    v.push_back((u >> 16) & 0xff); v.push_back((u >> 24) & 0xff);
}
void putU32LE(std::vector<uint8_t>& v, uint32_t u) {
    v.push_back(u & 0xff); v.push_back((u >> 8) & 0xff);
    v.push_back((u >> 16) & 0xff); v.push_back((u >> 24) & 0xff);
}

// IEEE binary16 conversion with round-to-nearest-even (validated in selftest
// via an EXR round trip).
uint16_t f32ToF16(float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000u;
    uint32_t e23 = (x >> 23) & 0xffu;
    uint32_t man = x & 0x007fffffu;
    if (e23 == 0xffu)  // inf / nan
        return uint16_t(sign | 0x7c00u | (man ? 0x0200u : 0u));
    int exp = int(e23) - 127 + 15;
    if (exp >= 0x1f) return uint16_t(sign | 0x7c00u);  // overflow -> inf
    if (exp <= 0) {                                     // zero / subnormal
        if (exp < -10) return uint16_t(sign);
        man |= 0x00800000u;
        int shift = 14 - exp;
        uint32_t sub = man >> shift;
        uint32_t rem = man & ((1u << shift) - 1u);
        uint32_t halfp = 1u << (shift - 1);
        if (rem > halfp || (rem == halfp && (sub & 1u))) ++sub;
        return uint16_t(sign | sub);
    }
    uint16_t h = uint16_t(sign | (uint32_t(exp) << 10) | (man >> 13));
    uint32_t rem = man & 0x1fffu;
    if (rem > 0x1000u || (rem == 0x1000u && (h & 1u))) ++h;
    return h;
}

// ------------------------------------------------------- PNG16 writer
void pngChunk(std::vector<uint8_t>& out, const char* type, const uint8_t* data, size_t len) {
    auto be32 = [](uint32_t v) {
        std::vector<uint8_t> b{uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
        return b;
    };
    auto push = [&](uint32_t v) { for (int i = 3; i >= 0; --i) out.push_back(uint8_t(v >> (8*i))); };
    push(uint32_t(len));
    uint32_t crc = crc32(0L, Z_NULL, 0);
    std::vector<uint8_t> typed;
    for (int i = 0; i < 4; ++i) { out.push_back(uint8_t(type[i])); typed.push_back(uint8_t(type[i])); }
    crc = crc32(crc, typed.data(), 4);
    if (len) {
        out.insert(out.end(), data, data + len);
        crc = crc32(crc, data, uint32_t(len));
    }
    push(crc);
}

}  // anonymous namespace

// --------------------------------------------------------------- loading
namespace {
// Reads the JPEG quantization tables (DQT) and converts them into the expected
// quantization-noise std per pixel: each DCT coefficient is rounded to a multiple
// of Q, i.e. uniform error of variance Q^2/12; with an orthonormal 8x8 DCT the
// pixel-domain variance is the mean over the 64 coefficients.
void readJpegPrior(const std::string& path, SdrImage& img) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return;
    std::vector<uint8_t> b(1 << 16);
    f.read(reinterpret_cast<char*>(b.data()), std::streamsize(b.size()));
    b.resize(size_t(f.gcount()));
    if (b.size() < 4 || b[0] != 0xFF || b[1] != 0xD8) return;
    double var[4] = {0, 0, 0, 0};
    bool have[4] = {false, false, false, false};
    size_t i = 2;
    while (i + 4 <= b.size() && b[i] == 0xFF) {
        uint8_t m = b[i + 1];
        if (m == 0xDA || m == 0xD9) break;  // start of scan / end
        size_t len = size_t(b[i + 2]) << 8 | b[i + 3];
        if (len < 2 || i + 2 + len > b.size()) break;
        if (m == 0xDB) {
            size_t p = i + 4, end = i + 2 + len;
            while (p < end) {
                int prec = b[p] >> 4, id = b[p] & 15;
                size_t n = prec ? 128 : 64;
                if (p + 1 + n > end || id > 3) break;
                // DQT entries are in zigzag order: the first 10 are the low
                // frequencies (u+v <= 3). High-frequency steps are large but those
                // coefficients are simply zeroed, so they do not act as noise; the
                // low-frequency steps set the visible blocking/mosquito level.
                double s2 = 0.0;
                for (int k = 0; k < 10; ++k) {
                    double q = prec ? double(b[p + 1 + 2 * k] << 8 | b[p + 2 + 2 * k]) : double(b[p + 1 + k]);
                    s2 += q * q;
                }
                var[id] = s2 / 10.0 / 12.0;
                if (id == 0) {
                    static const uint8_t zz[64] = {
                        0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48,
                        41, 34, 27, 20, 13, 6, 7, 14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22,
                        15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55,
                        62, 63};
                    for (int k = 0; k < 64; ++k)
                        img.prior.lumaQ[zz[k]] = uint16_t(prec ? (b[p + 1 + 2 * k] << 8 | b[p + 2 + 2 * k]) : b[p + 1 + k]);
                    img.prior.hasLumaTable = true;
                }
                have[id] = true;
                p += 1 + n;
            }
        }
        i += 2 + len;
    }
    if (!have[0]) return;
    img.prior.sigmaLuma = std::sqrt(var[0]) / 255.0;
    img.prior.sigmaChroma = std::sqrt(have[1] ? var[1] : var[0]) / 255.0;
}
}  // namespace

SdrImage loadSdr(const std::string& path) {
    std::call_once(g_stbInitFlag, [] {});
    SdrImage img;
    img.source = path;
    std::string lower = path;
    for (auto& c : lower) c = char(std::tolower((unsigned char)c));
    if (lower.size() > 4 && lower.substr(lower.size() - 4) == ".jpg") img.codec = "jpeg";
    else if (lower.size() > 5 && lower.substr(lower.size() - 5) == ".jpeg") img.codec = "jpeg";
    else img.codec = "png";

    if (img.codec == "jpeg") readJpegPrior(path, img);

    int w = 0, h = 0, n = 0;
    img.bits = stbi_is_16_bit(path.c_str()) ? 16 : 8;
    uint16_t* d16 = stbi_load_16(path.c_str(), &w, &h, &n, 3);
    if (d16) {
        img.width = w; img.height = h;
        img.px.assign(size_t(w) * h * 3, 0);
        std::memcpy(img.px.data(), d16, size_t(w) * h * 3 * sizeof(uint16_t));
        stbi_image_free(d16);
        return img;
    }
    uint8_t* d8 = stbi_load(path.c_str(), &w, &h, &n, 3);
    if (!d8) throw Error("failed to decode '" + path + "': " + (stbi_failure_reason() ? stbi_failure_reason() : "unknown"));
    img.width = w; img.height = h;
    img.px.resize(size_t(w) * h * 3);
    for (size_t i = 0; i < img.px.size(); ++i) img.px[i] = uint16_t(d8[i]) * 257u;
    stbi_image_free(d8);
    return img;
}

// -------------------------------------------------------------- PNG16 out
bool writePng16(const std::string& path, const ImageF& img,
                bool hdrPq, int primariesCode) {
    if (img.empty()) return false;
    const int w = img.width, h = img.height;
    // raw scanlines: filter byte 0 + RGB 16-bit big-endian
    std::vector<uint8_t> raw((size_t(w) * 6 + 1) * h, 0);
    for (int y = 0; y < h; ++y) {
        uint8_t* r = raw.data() + size_t(y) * (size_t(w) * 6 + 1) + 1;  // +1: filter byte
        for (int x = 0; x < w; ++x) {
            const float* p = img.row(y) + size_t(x) * 3;
            for (int c = 0; c < 3; ++c) {
                float v = p[c] * 65535.f;
                v = std::clamp(v, 0.f, 65535.f);
                uint32_t q = uint32_t(v + 0.5f);
                *r++ = uint8_t(q >> 8);
                *r++ = uint8_t(q & 0xff);
            }
        }
    }
    uLongf clen = compressBound(uLong(raw.size()));
    std::vector<uint8_t> comp(clen);
    if (compress2(comp.data(), &clen, raw.data(), uLong(raw.size()), 6) != Z_OK) return false;
    comp.resize(clen);

    std::vector<uint8_t> ihdr(13);
    auto be = [&](int idx, uint32_t v) {
        for (int i = 0; i < 4; ++i) ihdr[idx + i] = uint8_t(v >> (8 * (3 - i)));
    };
    be(0, uint32_t(w)); be(4, uint32_t(h));
    ihdr[8] = 16; ihdr[9] = 2; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;

    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> out;
    const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    out.insert(out.end(), sig, sig + 8);
    pngChunk(out, "IHDR", ihdr.data(), ihdr.size());
    if (hdrPq) {
        // cICP (PNG 3rd edition) is exactly FOUR bytes, one each:
        //   colour primaries | transfer | matrix coefficients | video-full-range flag
        // (ITU-T H.273 code points). Strict decoders such as ffmpeg's reject any
        // other layout, so this must not be padded or widened.
        uint8_t cicp[4] = {uint8_t(primariesCode),  // 9 = BT.2020, 12 = P3-D65
                           16,                      // 16 = SMPTE ST 2084 (PQ)
                           0,                       // 0 = RGB (identity matrix)
                           1};                      // 1 = full range
        pngChunk(out, "cICP", cicp, sizeof cicp);
    }
    pngChunk(out, "IDAT", comp.data(), comp.size());
    pngChunk(out, "IEND", nullptr, 0);
    f.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
    return bool(f);
}

// ---------------------------------------------------------------- PFM out
bool writePfm(const std::string& path, const ImageF& img) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    std::string hdr = "PF\n" + std::to_string(img.width) + " " + std::to_string(img.height) + "\n-1.0\n";
    f.write(hdr.data(), std::streamsize(hdr.size()));
    // PFM rows are stored bottom-up
    for (int y = img.height - 1; y >= 0; --y)
        f.write(reinterpret_cast<const char*>(img.row(y)), std::streamsize(img.width * 3 * sizeof(float)));
    return bool(f);
}

// ------------------------------------------------------- EXR patch helpers
namespace {

struct ExrAttrRaw {
    std::vector<uint8_t> bytes;
};

ExrAttrRaw attrChromaticities(const color::Primaries& p) {
    ExrAttrRaw a;
    const std::string name = "chromaticities";
    const std::string type = "chromaticities";
    a.bytes.insert(a.bytes.end(), name.begin(), name.end()); a.bytes.push_back(0);
    a.bytes.insert(a.bytes.end(), type.begin(), type.end()); a.bytes.push_back(0);
    putU32LE(a.bytes, 32);
    putF32LE(a.bytes, float(p.rx)); putF32LE(a.bytes, float(p.ry));
    putF32LE(a.bytes, float(p.gx)); putF32LE(a.bytes, float(p.gy));
    putF32LE(a.bytes, float(p.bx)); putF32LE(a.bytes, float(p.by));
    putF32LE(a.bytes, float(p.wx)); putF32LE(a.bytes, float(p.wy));
    return a;
}
ExrAttrRaw attrString(const std::string& name, const std::string& value) {
    ExrAttrRaw a;
    a.bytes.insert(a.bytes.end(), name.begin(), name.end()); a.bytes.push_back(0);
    const std::string type = "string";
    a.bytes.insert(a.bytes.end(), type.begin(), type.end()); a.bytes.push_back(0);
    putU32LE(a.bytes, uint32_t(value.size()));
    a.bytes.insert(a.bytes.end(), value.begin(), value.end());
    return a;
}

// tinyexr SaveEXR: ZIP (16 rows/chunk) for images >= 16px (NONE, 1 row/chunk,
// only for tiny images). OpenEXR file layout: [magic][version][header attrs]
// [0 terminator][offset table: ceil(h/rowsPerChunk) x 64-bit absolute chunk
// offsets][chunks]. Inserting header attributes shifts the offset table and
// every chunk offset by the insertion length.
bool patchExrHeader(std::vector<uint8_t>& buf, int width, int height,
                    const std::vector<ExrAttrRaw>& attrs) {
    if (buf.size() < 12) return false;
    const uint8_t magic[4] = {0x76, 0x2f, 0x31, 0x01};
    if (std::memcmp(buf.data(), magic, 4) != 0) return false;
    // parse attributes from byte 8 until the header terminator
    size_t pos = 8, lastAttrEnd = 8;
    while (true) {
        if (pos >= buf.size()) return false;
        size_t n0 = pos;
        while (pos < buf.size() && buf[pos] != 0) ++pos;
        if (pos >= buf.size()) return false;
        ++pos;  // name null
        size_t t0 = pos;
        while (pos < buf.size() && buf[pos] != 0) ++pos;
        if (pos >= buf.size()) return false;
        ++pos;  // type null
        if (pos + 4 > buf.size()) return false;
        uint32_t sz = uint32_t(buf[pos]) | uint32_t(buf[pos+1]) << 8
                    | uint32_t(buf[pos+2]) << 16 | uint32_t(buf[pos+3]) << 24;
        pos += 4 + sz;
        lastAttrEnd = pos;
        if (pos < buf.size() && buf[pos] == 0) { ++pos; break; }  // terminator
        if (pos >= buf.size()) return false;
    }
    size_t tableStart = pos;  // offset table starts right after the terminator
    const int rowsPerChunk = (width < 16 && height < 16) ? 1 : 16;
    size_t tableEntries = size_t((height + rowsPerChunk - 1) / rowsPerChunk);
    if (tableStart + tableEntries * 8 > buf.size()) return false;
    size_t insertLen = 0;
    for (const auto& a : attrs) insertLen += a.bytes.size();
    std::vector<uint8_t> out;
    out.reserve(buf.size() + insertLen);
    out.insert(out.end(), buf.begin(), buf.begin() + long(lastAttrEnd));
    for (const auto& a : attrs) out.insert(out.end(), a.bytes.begin(), a.bytes.end());
    out.push_back(0);  // header terminator
    for (size_t i = 0; i < tableEntries; ++i) {  // shifted offset table
        const uint8_t* p = &buf[tableStart + i * 8];
        uint64_t o = uint64_t(p[0]) | uint64_t(p[1]) << 8 | uint64_t(p[2]) << 16
                   | uint64_t(p[3]) << 24 | uint64_t(p[4]) << 32 | uint64_t(p[5]) << 40
                   | uint64_t(p[6]) << 48 | uint64_t(p[7]) << 56;
        o += insertLen;
        for (int k = 0; k < 8; ++k) out.push_back(uint8_t(o >> (8 * k)));
    }
    out.insert(out.end(), buf.begin() + long(tableStart + tableEntries * 8), buf.end());
    buf.swap(out);
    return true;
}

}  // anonymous namespace

bool writeExrHalf(const std::string& path, const ImageF& img,
                  const std::string& primariesName,
                  const std::vector<std::pair<std::string, std::string>>& attributes) {
    if (img.empty()) return false;
    const char* err = nullptr;
    uint8_t* mem = nullptr;
    int ret = SaveEXRToMemory(img.px.data(), img.width, img.height, 3, /*fp16*/ 1,
                              &mem, &err);
    if (ret <= 0 || !mem) {  // success returns the buffer size; errors are negative
        if (mem) free(mem);
        throw Error(std::string("EXR encode failed: ") + (err ? err : "unknown"));
    }
    std::vector<uint8_t> buf(mem, mem + ret);
    free(mem);

    std::vector<ExrAttrRaw> attrs;
    if (primariesName == "ACES2065-1") attrs.push_back(attrChromaticities(color::kAP0));
    else if (primariesName == "ACESAP1") attrs.push_back(attrChromaticities(color::kAP1));
    else if (primariesName == "P3D65") attrs.push_back(attrChromaticities(color::kP3D65));
    else if (primariesName == "BT2020") attrs.push_back(attrChromaticities(color::kBT2020));
    else if (primariesName == "BT709") attrs.push_back(attrChromaticities(color::kBT709));
    for (const auto& kv : attributes) attrs.push_back(attrString(kv.first, kv.second));
    if (!patchExrHeader(buf, img.width, img.height, attrs)) {
        // fall back to the un-patched (still valid) EXR rather than failing
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(buf.data()), std::streamsize(buf.size()));
        return bool(f);
    }
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(buf.data()), std::streamsize(buf.size()));
    return bool(f);
}

}  // namespace io
}  // namespace lumabridge
