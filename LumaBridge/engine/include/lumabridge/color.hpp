// SPDX-License-Identifier: MIT
// LumaBridge — color science core.
//
// Implements the standard transforms the pipeline is built on:
//   * transfer functions: sRGB EOTF/OETF, BT.709 OETF, SMPTE ST 2084 (PQ),
//     ACEScct log encoding
//   * RGB<->XYZ matrices derived from primaries at runtime (no hand-typed
//     matrices for arbitrary gamuts; self-test validates the solver against
//     published reference matrices for BT.709 and ACES AP0->AP1)
//   * CIE 1931 xy utilities, point-in-gamut tests
//   * CIELAB and CIEDE2000 for the fidelity metrics
//
// References: IEC 61966-2-1 (sRGB), ITU-R BT.709/BT.2020, SMPTE ST 2084,
// ITU-R BT.2100, SMPTE ST 2065-1 (ACES2065-1), Academy S-2014-004 (ACEScc/ct),
// Sharma et al. 2005 (CIEDE2000).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace lumabridge {
namespace color {

// ---------------------------------------------------------------- matrices
using Mat3 = std::array<std::array<double, 3>, 3>;  // row-major
using Vec3 = std::array<double, 3>;

inline Vec3 mul(const Mat3& m, const Vec3& v) {
    return {m[0][0]*v[0]+m[0][1]*v[1]+m[0][2]*v[2],
            m[1][0]*v[0]+m[1][1]*v[1]+m[1][2]*v[2],
            m[2][0]*v[0]+m[2][1]*v[1]+m[2][2]*v[2]};
}
inline Mat3 mul(const Mat3& a, const Mat3& b) {
    Mat3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            for (int k = 0; k < 3; ++k) r[i][j] += a[i][k]*b[k][j];
    return r;
}
inline Mat3 inverse(const Mat3& m) {
    double det = m[0][0]*(m[1][1]*m[2][2]-m[1][2]*m[2][1])
               - m[0][1]*(m[1][0]*m[2][2]-m[1][2]*m[2][0])
               + m[0][2]*(m[1][0]*m[2][1]-m[1][1]*m[2][0]);
    Mat3 r{};
    r[0][0] =  (m[1][1]*m[2][2]-m[1][2]*m[2][1])/det;
    r[0][1] = -(m[0][1]*m[2][2]-m[0][2]*m[2][1])/det;
    r[0][2] =  (m[0][1]*m[1][2]-m[0][2]*m[1][1])/det;
    r[1][0] = -(m[1][0]*m[2][2]-m[1][2]*m[2][0])/det;
    r[1][1] =  (m[0][0]*m[2][2]-m[0][2]*m[2][0])/det;
    r[1][2] = -(m[0][0]*m[1][2]-m[0][2]*m[1][0])/det;
    r[2][0] =  (m[1][0]*m[2][1]-m[1][1]*m[2][0])/det;
    r[2][1] = -(m[0][0]*m[2][1]-m[0][1]*m[2][0])/det;
    r[2][2] =  (m[0][0]*m[1][1]-m[0][1]*m[1][0])/det;
    return r;
}

// ------------------------------------------------------------ primaries
struct Primaries {
    double rx, ry, gx, gy, bx, by, wx, wy;
};

// BT.709 / sRGB, D65
constexpr Primaries kBT709  {0.640, 0.330, 0.300, 0.600, 0.150, 0.060, 0.3127, 0.3290};
// DCI-P3 D65 (display P3 / SDR-P3), D65
constexpr Primaries kP3D65  {0.680, 0.320, 0.265, 0.690, 0.150, 0.060, 0.3127, 0.3290};
// ITU-R BT.2020, D65
constexpr Primaries kBT2020 {0.708, 0.292, 0.170, 0.797, 0.131, 0.046, 0.3127, 0.3290};
// ACES AP0 (SMPTE ST 2065-1), ACES white
constexpr Primaries kAP0    {0.7347, 0.2653, 0.0000, 1.0000, 0.0001, -0.0770, 0.32168, 0.33767};
// ACES AP1 (working space of the ACEScc/ct/cg encodings), ACES white
constexpr Primaries kAP1    {0.713, 0.293, 0.165, 0.830, 0.128, 0.044, 0.32168, 0.33767};

// Build RGB->XYZ for a given set of primaries (normalized so the white point
// maps to XYZ with Y = 1). Returns the matrix and the per-channel scale S
// that was solved for.
inline Mat3 rgbToXyz(const Primaries& p) {
    double Xr = p.rx/p.ry, Xg = p.gx/p.gy, Xb = p.bx/p.by;
    double Zr = (1-p.rx-p.ry)/p.ry, Zg = (1-p.gx-p.gy)/p.gy, Zb = (1-p.bx-p.by)/p.by;
    // Columns: R, G, B primary XYZ vectors
    Mat3 m0 = {{ {Xr, Xg, Xb}, {1.0, 1.0, 1.0}, {Zr, Zg, Zb} }};
    Vec3 w = {p.wx/p.wy, 1.0, (1-p.wx-p.wy)/p.wy};
    Vec3 s = mul(inverse(m0), w);  // per-channel scales
    Mat3 m{};
    for (int j = 0; j < 3; ++j) {
        m[0][j] = s[j]*m0[0][j];
        m[1][j] = s[j]*m0[1][j];
        m[2][j] = s[j]*m0[2][j];
    }
    return m;
}
// Luma weights for a gamut = row 2 of its RGB->XYZ matrix.
inline Vec3 lumaWeights(const Primaries& p) {
    Mat3 m = rgbToXyz(p);
    return {m[1][0], m[1][1], m[1][2]};
}
inline Mat3 xyzToRgb(const Primaries& p) { return inverse(rgbToXyz(p)); }

// Bradford chromatic adaptation between two white points (CIE xy). Required
// whenever a transform crosses white points — e.g. D65 display gamuts into
// ACES (D60-ish white). Without it neutrals pick up a colour cast.
inline Mat3 bradfordAdapt(double sx, double sy, double dx, double dy) {
    const Mat3 MA = {{{{0.8951, 0.2664, -0.1614}},
                      {{-0.7502, 1.7135, 0.0367}},
                      {{0.0389, -0.0685, 1.0296}}}};
    Vec3 ws = mul(MA, Vec3{sx / sy, 1.0, (1.0 - sx - sy) / sy});
    Vec3 wd = mul(MA, Vec3{dx / dy, 1.0, (1.0 - dx - dy) / dy});
    Mat3 D = {{{{wd[0] / ws[0], 0.0, 0.0}}, {{0.0, wd[1] / ws[1], 0.0}}, {{0.0, 0.0, wd[2] / ws[2]}}}};
    return mul(inverse(MA), mul(D, MA));
}

// Linear RGB(from) -> linear RGB(to), Bradford-adapted when the white points
// differ. Neutrals map to neutrals by construction.
inline Mat3 rgbToRgb(const Primaries& from, const Primaries& to) {
    Mat3 cat = bradfordAdapt(from.wx, from.wy, to.wx, to.wy);
    return mul(xyzToRgb(to), mul(cat, rgbToXyz(from)));
}

// ------------------------------------------------------ transfer functions
namespace xf {

// sRGB display EOTF (decode): encoded signal -> linear, linear white = 1.0
inline double srgbToLinear(double v) {
    if (v <= 0.0) return 0.0;
    if (v >= 1.0) return 1.0;
    return v <= 0.04045 ? v/12.92 : std::pow((v+0.055)/1.055, 2.4);
}
inline double linearToSrgb(double v) {
    if (v <= 0.0) return 0.0;
    if (v >= 1.0) return 1.0;
    return v <= 0.0031308 ? 12.92*v : 1.055*std::pow(v, 1.0/2.4)-0.055;
}

// ITU-R BT.709 OETF (camera encode). Use for video-flagged SDR sources.
inline double bt709ToLinear(double v) {
    if (v <= 0.0) return 0.0;
    if (v >= 1.0) return 1.0;
    return v < 0.081 ? v/4.5 : std::pow((v+0.099)/1.099, 1.0/0.45);
}
inline double linearToBt709(double v) {
    if (v <= 0.0) return 0.0;
    if (v >= 1.0) return 1.0;
    return v < 0.018 ? 4.5*v : 1.099*std::pow(v, 0.45)-0.099;
}

// SMPTE ST 2084 (PQ). Input/Output: normalized code value [0,1] <-> absolute
// linear luminance in cd/m^2.
inline double pqEotf(double e) {           // code value -> nits
    if (e <= 0.0) return 0.0;
    if (e >= 1.0) return 10000.0;
    constexpr double m1 = 2610.0/16384.0, m2 = 2523.0/4096.0*128.0;
    constexpr double c1 = 3424.0/4096.0, c2 = 2413.0/4096.0*32.0, c3 = 2392.0/4096.0*32.0;
    double p = std::pow(e, 1.0/m2);
    double num = p-c1, den = c2-c3*p;
    double y = num/den;
    if (y < 0.0) y = 0.0;
    return 10000.0*std::pow(y, 1.0/m1);
}
inline double pqOetf(double yNits) {       // nits -> code value
    if (yNits <= 0.0) return 0.0;
    if (yNits >= 10000.0) return 1.0;
    constexpr double m1 = 2610.0/16384.0, m2 = 2523.0/4096.0*128.0;
    constexpr double c1 = 3424.0/4096.0, c2 = 2413.0/4096.0*32.0, c3 = 2392.0/4096.0*32.0;
    double yn = yNits/10000.0;
    double p = std::pow(yn, m1);
    return std::pow((c1+c2*p)/(1.0+c3*p), m2);
}

// ACEScct log encoding (Academy S-2014-004). Operates on AP1 linear values.
inline double acescctToLinear(double c) {
    constexpr double linThresh = 0.155251141552511;
    if (c < linThresh) return (c-0.0729054714)/10.540424269;
    return std::pow(2.0, c*17.52-9.72);
}
inline double linearToAcescct(double x) {
    if (x < 0.0078125) return 10.540424269*x+0.0729054714;  // S-2014-004
    return (std::log2(x)+9.72)/17.52;
}

}  // namespace xf

// ------------------------------------------------- ACES 2.0 tone scale
// The tone scale of the ACES 2.0 Output Transform (the "Daniele Evo" curve):
// scene-linear (0.18 = mid grey) <-> display luminance in nits for a display
// with the given peak. It is analytic and exactly invertible, which is what
// makes a scene-referred deliverable possible: scene = inverse(display).
//
// Designed anchors (checked by `lumabridge selftest`):
//   forward(0.18)  = 10.013 * (1 + 0.14 * log2(peak/100)) nits   (mid grey)
//   forward(r_hit) = peak                                         (clip point)
struct AcesToneScale {
    double n = 1000.0, m2 = 0.0, s2 = 0.0, rHit = 0.0, cT = 0.0, m0 = 0.0;
    static constexpr double g = 1.15, t1 = 0.04, nR = 100.0;
    explicit AcesToneScale(double peakNits) : n(peakNits) {
        const double c = 0.18, cD = 10.013, wG = 0.14, rMin = 128.0, rMax = 896.0;
        rHit = rMin + (rMax - rMin) * (std::log(n / nR) / std::log(10000.0 / 100.0));
        m0 = n / nR;
        const double m1 = 0.5 * (m0 + std::sqrt(m0 * (m0 + 4.0 * t1)));
        const double u = std::pow((rHit / m1) / ((rHit / m1) + 1.0), g);
        const double m = m1 / u;
        const double wI = std::log(n / 100.0) / std::log(2.0);
        cT = cD / nR * (1.0 + wI * wG);
        const double gIp = 0.5 * (cT + std::sqrt(cT * (cT + 4.0 * t1)));
        const double r = std::pow(gIp / m, 1.0 / g);
        const double gIpp2 = -(m1 * r) / (r - 1.0);
        const double w2 = c / gIpp2;
        s2 = w2 * m1;
        const double u2 = std::pow((rHit / m1) / ((rHit / m1) + w2), g);
        m2 = m1 / u2;
    }
    // scene-linear -> display nits
    double forward(double x) const {
        if (x <= 0.0) return 0.0;
        const double f = m2 * std::pow(x / (x + s2), g);
        return std::max(0.0, f * f / (f + t1)) * nR;
    }
    // display nits -> scene-linear (display peak maps to rHit)
    double inverse(double nits) const {
        double h = nits / nR;
        if (h <= 0.0) return 0.0;
        if (h > m0) h = m0;
        const double f = 0.5 * (h + std::sqrt(h * (h + 4.0 * t1)));
        const double r = std::pow(f / m2, 1.0 / g);
        return r >= 1.0 ? rHit : s2 * r / (1.0 - r);
    }
};

// ---------------------------------------------------------------- CIE xy
inline void xyzToXyY(double X, double Y, double Z, double& x, double& y) {
    double s = X+Y+Z;
    if (s <= 1e-12) { x = 0.3127; y = 0.3290; return; }  // achromatic default (D65)
    x = X/s; y = Y/s;
}

// Point inside the RGB primary triangle of `p` (CIE 1931 xy space)?
// `tol` is in barycentric units (~1e-4 in xy). Colours that sit exactly ON the
// gamut boundary (pure primaries, their mixtures) must count as inside; with
// 7-digit matrices they otherwise land a hair outside their own triangle.
inline bool xyInGamut(double x, double y, const Primaries& p, double tol = 5e-4) {
    // Barycentric test with vertices in xy chromaticity space.
    double ax = p.rx, ay = p.ry, bx = p.gx, by = p.gy, cx = p.bx, cy = p.by;
    double det = (by-cy)*(ax-cx)+(cx-bx)*(ay-cy);
    if (std::fabs(det) < 1e-15) return false;
    double l1 = ((by-cy)*(x-cx)+(cx-bx)*(y-cy))/det;
    double l2 = ((cy-ay)*(x-cx)+(ax-cx)*(y-cy))/det;
    double l3 = 1.0-l1-l2;
    return l1 >= -tol && l2 >= -tol && l3 >= -tol;
}

// ---------------------------------------------------------------- CIELAB
inline void xyzToLab(double X, double Y, double Z, double& L, double& a, double& b) {
    // CIE 1931 2-deg D65 reference white.
    constexpr double Xn = 0.95047, Yn = 1.00000, Zn = 1.08883;
    auto f = [](double t) { return t > 216.0/24389.0 ? std::cbrt(t) : (24389.0/27.0*t+16.0)/116.0; };
    double fx = f(X/Xn), fy = f(Y/Yn), fz = f(Z/Zn);
    L = 116.0*fy-16.0;
    a = 500.0*(fx-fy);
    b = 200.0*(fy-fz);
}

// CIEDE2000 (Sharma et al. 2005 reference implementation).
inline double ciede2000(double L1, double a1, double b1,
                        double L2, double a2, double b2) {
    constexpr double kL = 1.0, kC = 1.0, kH = 1.0;
    const double pi = 3.14159265358979323846;
    double C1 = std::sqrt(a1*a1+b1*b1), C2 = std::sqrt(a2*a2+b2*b2);
    double Cbar = 0.5*(C1+C2);
    double G = 0.5*(1.0-std::sqrt(std::pow(Cbar, 7.0)/(std::pow(Cbar, 7.0)+std::pow(25.0, 7.0))));
    double a1p = (1.0+G)*a1, a2p = (1.0+G)*a2;
    double C1p = std::sqrt(a1p*a1p+b1*b1), C2p = std::sqrt(a2p*a2p+b2*b2);
    auto atan2deg = [pi](double y, double x) {
        if (x == 0.0 && y == 0.0) return 0.0;
        double h = std::atan2(y, x)*180.0/pi;
        return h < 0.0 ? h+360.0 : h;
    };
    double h1p = atan2deg(b1, a1p), h2p = atan2deg(b2, a2p);
    double dLp = L2-L1;
    double dCp = C2p-C1p;
    double dhp = 0.0;
    if (C1p*C2p != 0.0) {
        dhp = h2p-h1p;
        if (dhp > 180.0) dhp -= 360.0;
        else if (dhp < -180.0) dhp += 360.0;
    }
    double dHp = 2.0*std::sqrt(C1p*C2p)*std::sin(dhp*pi/360.0);
    double Lbarp = 0.5*(L1+L2);
    double Cbarp = 0.5*(C1p+C2p);
    double hbarp = h1p+h2p;
    if (C1p*C2p != 0.0) {
        if (std::fabs(h1p-h2p) > 180.0) {
            if (h1p+h2p < 360.0) hbarp += 360.0; else hbarp -= 360.0;
        }
        hbarp *= 0.5;
    }
    double T = 1.0-0.17*std::cos((hbarp-30.0)*pi/180.0)
                  +0.24*std::cos(2.0*hbarp*pi/180.0)
                  +0.32*std::cos((3.0*hbarp+6.0)*pi/180.0)
                  -0.20*std::cos((4.0*hbarp-63.0)*pi/180.0);
    double dTheta = 30.0*std::exp(-std::pow((hbarp-275.0)/25.0, 2.0));
    double RC = 2.0*std::sqrt(std::pow(Cbarp, 7.0)/(std::pow(Cbarp, 7.0)+std::pow(25.0, 7.0)));
    double SL = 1.0+0.015*std::pow(Lbarp-50.0, 2.0)/std::sqrt(20.0+std::pow(Lbarp-50.0, 2.0));
    double SC = 1.0+0.045*Cbarp;
    double SH = 1.0+0.015*Cbarp*T;
    double RT = -std::sin(2.0*dTheta*pi/180.0)*RC;
    double dL = dLp/(kL*SL), dC = dCp/(kC*SC), dH = dHp/(kH*SH);
    return std::sqrt(std::max(0.0, dL*dL+dC*dC+dH*dH+RT*dC*dH));
}

}  // namespace color
}  // namespace lumabridge
