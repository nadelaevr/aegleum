#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace pet::cpr {

struct Vec3 {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;
};

inline Vec3 add(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 sub(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 mul(Vec3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
inline double dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline double len(Vec3 a) { return std::sqrt(dot(a, a)); }
inline Vec3 norm(Vec3 a) {
  const double l = len(a);
  return l > 1e-12 ? mul(a, 1.0 / l) : Vec3{1.0, 0.0, 0.0};
}
inline Vec3 rotateAround(Vec3 v, Vec3 axis, double angle) {
  axis = norm(axis);
  const double c = std::cos(angle);
  const double s = std::sin(angle);
  return add(add(mul(v, c), mul(cross(axis, v), s)), mul(axis, dot(axis, v) * (1.0 - c)));
}

struct CurveFrame {
  std::vector<Vec3> curve;
  std::vector<double> cum;
  std::vector<Vec3> frameT;
  std::vector<Vec3> frameN;
  std::vector<Vec3> frameB;
  double lengthMm = 0.0;
};

// Patient Superior (+Z in DICOM LPS) unit vector expressed in voxel-mm space,
// where patient_LPS(p) = origin + rowDir*p.x + colDir*p.y + nrmDir*p.z.
inline Vec3 superiorDirection(const double rowDir[3],
                              const double colDir[3],
                              const double nrmDir[3]) {
  const Vec3 sup{rowDir[2], colDir[2], nrmDir[2]};
  return len(sup) > 1e-9 ? norm(sup) : Vec3{0.0, 0.0, 1.0};
}

// Returns true when the end of the centerline is more Superior (higher patient
// LPS Z) than the start, meaning we should reverse control points so the
// cranial / superior end sits at s = 0 (TOP of Straightened CPR).
inline bool shouldReverseForSuperiorUp(const std::vector<Vec3>& pts, Vec3 supDir) {
  if (pts.size() < 2) return false;
  const Vec3 sup = len(supDir) > 1e-9 ? norm(supDir) : Vec3{0.0, 0.0, 1.0};
  const double zStart = dot(pts.front(), sup);
  const double zEnd = dot(pts.back(), sup);
  return zEnd > zStart + 1e-6;
}

// Reorder control points so the more Superior end is first (y = 0 at TOP).
// Optionally flip again when the user manually toggles orientation (hotkey V).
inline void orientControlPointsSuperiorFirst(std::vector<Vec3>& pts,
                                             Vec3 supDir,
                                             bool manualFlip = false) {
  bool rev = shouldReverseForSuperiorUp(pts, supDir);
  if (manualFlip) rev = !rev;
  if (rev) std::reverse(pts.begin(), pts.end());
}

// Clinical default transverse FOV for Straightened CPR:
// wide enough to see vessel wall, plaque, and immediate perivascular context,
// narrow enough to avoid far-field normal-ray self-intersection (|t| >> R).
inline double defaultStraightenedFovMm(double lengthMm) {
  return std::clamp(lengthMm * 0.9, 30.0, 80.0);
}

// Isotropic 1:1 mm/px auto-fit for Straightened CPR so the vessel fills ~88%
// of the viewport height without clipping its transverse FOV horizontally.
inline double fitStraightenedPixel(double lengthMm, double fovMm, int areaW, int areaH) {
  const double w = std::max(1.0, static_cast<double>(areaW) * 0.90);
  const double h = std::max(1.0, static_cast<double>(areaH) * 0.88);
  const double pxH = std::max(0.1, lengthMm) / h;
  const double pxW = std::max(0.1, fovMm) / w;
  return std::clamp(std::max(pxH, pxW), 0.01, 5.0);
}

// Transverse sampling direction (columns) and slab thickness direction at
// user rotation angle around the centerline tangent T(s).
inline Vec3 straightenedScanDir(Vec3 nrm, Vec3 bin, double angleRad) {
  return add(mul(nrm, std::cos(angleRad)), mul(bin, std::sin(angleRad)));
}

inline Vec3 straightenedSlabDir(Vec3 nrm, Vec3 bin, double angleRad) {
  return sub(mul(bin, std::cos(angleRad)), mul(nrm, std::sin(angleRad)));
}

// Build a uniform-arc-length centripetal Catmull-Rom centerline and a
// Double-Reflection Rotation-Minimizing Frame (Wang et al. 2008) with
// Gaussian-smoothed tangents so hand-clicked control points do not produce
// lateral zebra/folding artifacts.
inline CurveFrame buildCurveAndFrames(const std::vector<Vec3>& controlPts,
                                      Vec3 refU, Vec3 refV, Vec3 refN,
                                      double stepMm = 0.25) {
  CurveFrame out;
  stepMm = std::max(0.05, stepMm);

  std::vector<Vec3> nodes;
  nodes.reserve(controlPts.size());
  for (const Vec3& q : controlPts) {
    if (nodes.empty() || len(sub(q, nodes.back())) >= 0.5) nodes.push_back(q);
  }
  if (nodes.size() < 2) return out;

  // Step 1: dense centripetal Catmull-Rom polyline.
  std::vector<Vec3> dense;
  std::vector<double> denseCum;
  auto pushDense = [&](Vec3 q) {
    if (!dense.empty()) {
      const double d = len(sub(q, dense.back()));
      if (d < 1e-7) return;
      denseCum.push_back(denseCum.back() + d);
    } else {
      denseCum.push_back(0.0);
    }
    dense.push_back(q);
  };

  if (nodes.size() == 2) {
    const double total = len(sub(nodes[1], nodes[0]));
    const int n = std::max(2, static_cast<int>(std::ceil(total / stepMm)));
    out.curve.reserve(static_cast<std::size_t>(n) + 1);
    out.cum.reserve(static_cast<std::size_t>(n) + 1);
    for (int i = 0; i <= n; ++i) {
      const double u = static_cast<double>(i) / n;
      out.curve.push_back(add(nodes[0], mul(sub(nodes[1], nodes[0]), u)));
      out.cum.push_back(total * u);
    }
    out.lengthMm = total;
  } else {
    const double denseStep = std::min(0.08, stepMm * 0.35);
    for (std::size_t i = 0; i + 1 < nodes.size(); ++i) {
      const Vec3 p1 = nodes[i], p2 = nodes[i + 1];
      const Vec3 p0 = i > 0 ? nodes[i - 1] : sub(mul(p1, 2.0), p2);
      const Vec3 p3 = i + 2 < nodes.size() ? nodes[i + 2] : sub(mul(p2, 2.0), p1);
      const double d1 = std::pow(std::max(len(sub(p1, p0)), 1e-4), 0.5);
      const double d2 = std::pow(std::max(len(sub(p2, p1)), 1e-4), 0.5);
      const double d3 = std::pow(std::max(len(sub(p3, p2)), 1e-4), 0.5);
      const double t0 = 0.0, t1 = d1, t2 = t1 + d2, t3 = t2 + d3;
      const int subSteps = std::max(4, static_cast<int>(std::ceil(len(sub(p2, p1)) / denseStep)));
      for (int k = (i == 0 ? 0 : 1); k <= subSteps; ++k) {
        const double t = t1 + (t2 - t1) * (static_cast<double>(k) / subSteps);
        const Vec3 a1 = add(mul(p0, (t1 - t) / (t1 - t0)), mul(p1, (t - t0) / (t1 - t0)));
        const Vec3 a2 = add(mul(p1, (t2 - t) / (t2 - t1)), mul(p2, (t - t1) / (t2 - t1)));
        const Vec3 a3 = add(mul(p2, (t3 - t) / (t3 - t2)), mul(p3, (t - t2) / (t3 - t2)));
        const Vec3 b1 = add(mul(a1, (t2 - t) / (t2 - t0)), mul(a2, (t - t0) / (t2 - t0)));
        const Vec3 b2 = add(mul(a2, (t3 - t) / (t3 - t1)), mul(a3, (t - t1) / (t3 - t1)));
        pushDense(add(mul(b1, (t2 - t) / (t2 - t1)), mul(b2, (t - t1) / (t2 - t1))));
      }
    }
    if (dense.size() < 2 || denseCum.back() <= 1e-6) return out;

    // Step 2: uniform arc-length resampling.
    const double totalLen = denseCum.back();
    const int nSeg = std::max(2, static_cast<int>(std::ceil(totalLen / stepMm)));
    out.curve.reserve(static_cast<std::size_t>(nSeg) + 1);
    out.cum.reserve(static_cast<std::size_t>(nSeg) + 1);
    std::size_t cursor = 0;
    for (int i = 0; i <= nSeg; ++i) {
      const double s = (i == nSeg) ? totalLen : (totalLen * static_cast<double>(i) / nSeg);
      while (cursor + 2 < dense.size() && denseCum[cursor + 1] < s) ++cursor;
      const double s0 = denseCum[cursor], s1 = denseCum[cursor + 1];
      const double u = (s1 > s0 + 1e-12) ? std::clamp((s - s0) / (s1 - s0), 0.0, 1.0) : 0.0;
      const Vec3 pt = add(dense[cursor], mul(sub(dense[cursor + 1], dense[cursor]), u));
      out.curve.push_back(pt);
      out.cum.push_back(s);
    }
    out.lengthMm = totalLen;
  }

  // Step 3: raw central-difference tangents, then Gaussian smoothing along arc length.
  const std::size_t n = out.curve.size();
  out.frameT.assign(n, Vec3{});
  out.frameN.assign(n, Vec3{});
  out.frameB.assign(n, Vec3{});
  if (n < 2) return out;

  std::vector<Vec3> rawT(n);
  for (std::size_t i = 0; i < n; ++i) {
    Vec3 d;
    if (i == 0) d = sub(out.curve[1], out.curve[0]);
    else if (i + 1 == n) d = sub(out.curve[n - 1], out.curve[n - 2]);
    else d = sub(out.curve[i + 1], out.curve[i - 1]);
    rawT[i] = len(d) > 1e-12 ? norm(d) : Vec3{1.0, 0.0, 0.0};
  }

  const double ds = out.lengthMm / static_cast<double>(n - 1);
  const double sigmaMm = std::clamp(out.lengthMm * 0.06, 1.0, 3.0);
  const int radius = (n > 3 && ds > 1e-6)
                         ? std::min(static_cast<int>(n - 1),
                                    static_cast<int>(std::ceil(2.5 * sigmaMm / ds)))
                         : 0;
  if (radius > 0) {
    const double inv2s2 = 0.5 / (sigmaMm * sigmaMm);
    for (std::size_t i = 0; i < n; ++i) {
      Vec3 acc{0.0, 0.0, 0.0};
      const int ja = std::max(0, static_cast<int>(i) - radius);
      const int jb = std::min(static_cast<int>(n) - 1, static_cast<int>(i) + radius);
      for (int j = ja; j <= jb; ++j) {
        const double dist = (static_cast<double>(j) - static_cast<double>(i)) * ds;
        const double w = std::exp(-dist * dist * inv2s2);
        acc = add(acc, mul(rawT[static_cast<std::size_t>(j)], w));
      }
      out.frameT[i] = len(acc) > 1e-9 ? norm(acc) : rawT[i];
    }
  } else {
    out.frameT = rawT;
  }

  // Step 4: Double-Reflection Rotation-Minimizing Frame (Wang et al. 2008).
  const Vec3 t0 = out.frameT[0];
  Vec3 n0 = sub(refU, mul(t0, dot(refU, t0)));
  if (len(n0) < 0.2) n0 = sub(refV, mul(t0, dot(refV, t0)));
  if (len(n0) < 0.2) n0 = sub(refN, mul(t0, dot(refN, t0)));
  if (len(n0) < 0.2) n0 = cross(t0, std::fabs(t0.x) < 0.9 ? Vec3{1, 0, 0} : Vec3{0, 1, 0});
  out.frameN[0] = norm(n0);
  out.frameB[0] = norm(cross(t0, out.frameN[0]));

  for (std::size_t i = 0; i + 1 < n; ++i) {
    const Vec3 v1 = sub(out.curve[i + 1], out.curve[i]);
    const double c1 = dot(v1, v1);
    const Vec3 tPrev = out.frameT[i];
    const Vec3 tCur = out.frameT[i + 1];
    const Vec3 nPrev = out.frameN[i];
    Vec3 nNext = nPrev;
    if (c1 > 1e-12) {
      const Vec3 rL = sub(nPrev, mul(v1, (2.0 / c1) * dot(v1, nPrev)));
      const Vec3 tL = sub(tPrev, mul(v1, (2.0 / c1) * dot(v1, tPrev)));
      const Vec3 v2 = sub(tCur, tL);
      const double c2 = dot(v2, v2);
      nNext = (c2 > 1e-12) ? sub(rL, mul(v2, (2.0 / c2) * dot(v2, rL))) : rL;
    }
    nNext = sub(nNext, mul(tCur, dot(nNext, tCur)));
    if (len(nNext) < 1e-6) nNext = nPrev;
    out.frameN[i + 1] = norm(nNext);
    out.frameB[i + 1] = norm(cross(tCur, out.frameN[i + 1]));
  }

  return out;
}

inline void sampleAt(const CurveFrame& cf, double s,
                     Vec3& point, Vec3& tangent, Vec3& nrm, Vec3& bin) {
  tangent = {1, 0, 0};
  nrm = {0, 1, 0};
  bin = {0, 0, 1};
  if (cf.curve.size() < 2 || cf.cum.size() != cf.curve.size()) {
    point = cf.curve.empty() ? Vec3{} : cf.curve.front();
    return;
  }
  const std::size_t last = cf.curve.size() - 1;
  std::size_t i = 0;
  double blend = 0.0;
  if (s <= 0.0) {
    i = 0;
    blend = 0.0;
  } else if (s >= cf.cum.back()) {
    i = last - 1;
    blend = 1.0;
  } else {
    i = static_cast<std::size_t>(
            std::upper_bound(cf.cum.begin(), cf.cum.end(), s) - cf.cum.begin()) - 1;
    const double segLen = cf.cum[i + 1] - cf.cum[i];
    blend = segLen > 1e-9 ? std::clamp((s - cf.cum[i]) / segLen, 0.0, 1.0) : 0.0;
  }
  const Vec3 seg = sub(cf.curve[i + 1], cf.curve[i]);
  point = add(cf.curve[i], mul(seg, blend));
  if (cf.frameT.size() == cf.curve.size() && cf.frameN.size() == cf.curve.size()) {
    Vec3 tn = add(mul(cf.frameT[i], 1.0 - blend), mul(cf.frameT[i + 1], blend));
    if (len(tn) < 0.5) tn = seg;
    tn = norm(tn);
    Vec3 fn = add(mul(cf.frameN[i], 1.0 - blend), mul(cf.frameN[i + 1], blend));
    fn = sub(fn, mul(tn, dot(fn, tn)));
    if (len(fn) < 1e-6) fn = cf.frameN[i];
    tangent = tn;
    nrm = norm(fn);
    bin = norm(cross(tn, nrm));
  } else {
    tangent = len(seg) > 1e-9 ? norm(seg) : Vec3{1, 0, 0};
    Vec3 n = cross(tangent, std::fabs(tangent.x) < 0.9 ? Vec3{1, 0, 0} : Vec3{0, 1, 0});
    nrm = norm(n);
    bin = norm(cross(tangent, nrm));
  }
}

// Exact 2D (s, t) -> 3D voxel-mm inverse mapping for Straightened CPR:
//   P(s, t) = C(s) + t * (N(s) cos(angle) + B(s) sin(angle))
inline Vec3 straightenedPoint3D(const CurveFrame& cf, double s, double t, double angleRad) {
  Vec3 pt, tan, nrm, bin;
  sampleAt(cf, s, pt, tan, nrm, bin);
  const Vec3 scan = straightenedScanDir(nrm, bin, angleRad);
  return add(pt, mul(scan, t));
}

// PCA eigen-decomposition of a 3D centerline (sorted descending: lambda1 >= lambda2 >= lambda3).
struct PcaAxes {
  Vec3 e1{0.0, 0.0, 1.0};  // dominant axis along the vessel
  Vec3 e2{1.0, 0.0, 0.0};  // secondary spread axis
  Vec3 e3{0.0, 1.0, 0.0};  // minimum variance axis (optimal projection viewing normal)
  double lambda1 = 0.0;
  double lambda2 = 0.0;
  double lambda3 = 0.0;
  bool ok = false;
};

inline PcaAxes computeCurvePca(const std::vector<Vec3>& curve) {
  PcaAxes out;
  if (curve.size() < 2) return out;
  Vec3 mu{0.0, 0.0, 0.0};
  for (const Vec3& p : curve) mu = add(mu, p);
  mu = mul(mu, 1.0 / static_cast<double>(curve.size()));

  double a[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
  for (const Vec3& p : curve) {
    const Vec3 d = sub(p, mu);
    a[0][0] += d.x * d.x; a[0][1] += d.x * d.y; a[0][2] += d.x * d.z;
    a[1][1] += d.y * d.y; a[1][2] += d.y * d.z;
    a[2][2] += d.z * d.z;
  }
  a[1][0] = a[0][1];
  a[2][0] = a[0][2];
  a[2][1] = a[1][2];

  // Jacobi rotations on 3x3 symmetric covariance matrix.
  double v[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  for (int iter = 0; iter < 30; ++iter) {
    int p = 0, q = 1;
    double maxOff = std::fabs(a[0][1]);
    if (std::fabs(a[0][2]) > maxOff) { p = 0; q = 2; maxOff = std::fabs(a[0][2]); }
    if (std::fabs(a[1][2]) > maxOff) { p = 1; q = 2; maxOff = std::fabs(a[1][2]); }
    if (maxOff < 1e-12) break;
    const double diff = a[q][q] - a[p][p];
    const double phi = 0.5 * std::atan2(2.0 * a[p][q], diff);
    const double c = std::cos(phi), s = std::sin(phi);
    const double app = a[p][p], aqq = a[q][q], apq = a[p][q];
    a[p][p] = c * c * app - 2.0 * s * c * apq + s * s * aqq;
    a[q][q] = s * s * app + 2.0 * s * c * apq + c * c * aqq;
    a[p][q] = a[q][p] = 0.0;
    const int r = 3 - p - q;
    const double apr = a[p][r], aqr = a[q][r];
    a[p][r] = a[r][p] = c * apr - s * aqr;
    a[q][r] = a[r][q] = s * apr + c * aqr;
    for (int i = 0; i < 3; ++i) {
      const double vip = v[i][p], viq = v[i][q];
      v[i][p] = c * vip - s * viq;
      v[i][q] = s * vip + c * viq;
    }
  }

  std::array<int, 3> ord{0, 1, 2};
  std::sort(ord.begin(), ord.end(), [&](int i, int j) { return a[i][i] > a[j][j]; });
  auto col = [&](int k) -> Vec3 { return norm({v[0][k], v[1][k], v[2][k]}); };
  out.e1 = col(ord[0]);
  out.e2 = col(ord[1]);
  out.e3 = norm(cross(out.e1, out.e2));
  out.lambda1 = std::max(0.0, a[ord[0]][ord[0]]);
  out.lambda2 = std::max(0.0, a[ord[1]][ord[1]]);
  out.lambda3 = std::max(0.0, a[ord[2]][ord[2]]);
  out.ok = out.lambda1 > 1e-9;
  return out;
}

// Orthonormal basis (U, V, N) for Projected CPR:
// - N is chosen perpendicular to the vessel's principal axis e1 (using refN
//   when it is already a good side view, or PCA minimum-variance axis e3 /
//   anatomical AP/LR view when refN looks down the barrel of the vessel).
// - Rotating by angleRad orbits N smoothly around e1.
// - V is aligned with -supDir (so Superior / Head is UP on screen) whenever
//   supDir has a meaningful projection onto the viewing plane.
struct ProjectionBasis {
  Vec3 U{1.0, 0.0, 0.0};
  Vec3 V{0.0, 1.0, 0.0};
  Vec3 N{0.0, 0.0, 1.0};
  Vec3 rotAxis{0.0, 0.0, 1.0};
  bool ok = false;
};

inline ProjectionBasis computeProjectionBasis(const std::vector<Vec3>& curve,
                                              Vec3 refU,
                                              Vec3 refN,
                                              Vec3 supDir,
                                              Vec3 apDir,
                                              Vec3 lrDir,
                                              double angleRad) {
  ProjectionBasis out;
  if (curve.size() < 2) return out;

  const PcaAxes pca = computeCurvePca(curve);
  Vec3 axis = pca.ok ? pca.e1 : norm(sub(curve.back(), curve.front()));
  if (len(axis) < 1e-6) axis = {0.0, 0.0, 1.0};
  out.rotAxis = axis;

  // Choose base normal N0 strictly perpendicular to principal axis.
  Vec3 n0{};
  const Vec3 rn = len(refN) > 1e-9 ? norm(refN) : Vec3{0.0, 0.0, 1.0};
  if (std::fabs(dot(rn, axis)) < 0.5) {
    // User's panel normal is already a good side view — orthogonalize against axis.
    n0 = norm(sub(rn, mul(axis, dot(rn, axis))));
  } else if (pca.ok && pca.lambda2 > pca.lambda1 * 0.01) {
    // Curve has clear 2D curvature plane (e1, e2): view along e3 to lay it out flat.
    n0 = norm(sub(pca.e3, mul(axis, dot(pca.e3, axis))));
  } else {
    // Straight or nearly straight vessel viewed down-the-barrel: prefer anatomical
    // Coronal (AP) then Sagittal (LR) then Axial (HF) side view.
    const Vec3 candidates[4] = {apDir, lrDir, supDir, Vec3{0.0, 1.0, 0.0}};
    double bestLen = -1.0;
    for (const Vec3& c : candidates) {
      if (len(c) < 1e-9) continue;
      const Vec3 cn = norm(c);
      const Vec3 perp = sub(cn, mul(axis, dot(cn, axis)));
      const double pl = len(perp);
      if (pl > bestLen) {
        bestLen = pl;
        n0 = norm(perp);
        if (pl > 0.7) break;  // strong preference for AP (coronal) on vertical vessels
      }
    }
    if (bestLen < 0.1) {
      const Vec3 alt = std::fabs(axis.x) < 0.9 ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
      n0 = norm(cross(axis, alt));
    }
  }

  out.N = norm(rotateAround(n0, axis, angleRad));

  // Orient screen V downward toward Inferior (-supDir) so Head / Superior is UP.
  const Vec3 inf = mul(len(supDir) > 1e-9 ? norm(supDir) : Vec3{0.0, 0.0, 1.0}, -1.0);
  const Vec3 vCand = sub(inf, mul(out.N, dot(inf, out.N)));
  if (len(vCand) > 0.25) {
    out.V = norm(vCand);
    out.U = norm(cross(out.V, out.N));
  } else {
    Vec3 uCand = sub(refU, mul(out.N, dot(refU, out.N)));
    if (len(uCand) < 0.2) uCand = sub(axis, mul(out.N, dot(axis, out.N)));
    if (len(uCand) < 0.2) {
      const Vec3 alt = std::fabs(out.N.x) < 0.9 ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
      uCand = cross(out.N, alt);
    }
    out.U = norm(uCand);
    out.V = norm(cross(out.N, out.U));
  }
  out.ok = true;
  return out;
}

struct ProjectionQuality {
  double projectedLengthRatio = 1.0;  // 2D projected arc length / 3D arc length
  int selfIntersections = 0;          // non-adjacent 2D polyline crossings
  bool heavyOverlap = false;          // true if vessel is severely foreshortened or self-crossing
};

inline ProjectionQuality evaluateProjectionQuality(const std::vector<Vec3>& curve,
                                                   double lengthMm,
                                                   Vec3 U, Vec3 V) {
  ProjectionQuality q;
  if (curve.size() < 2 || lengthMm <= 1e-6) return q;

  double projLen = 0.0;
  std::vector<double> pu, pv;
  pu.reserve(curve.size());
  pv.reserve(curve.size());
  for (std::size_t i = 0; i < curve.size(); ++i) {
    const double u = dot(curve[i], U);
    const double v = dot(curve[i], V);
    pu.push_back(u);
    pv.push_back(v);
    if (i > 0) projLen += std::hypot(u - pu[i - 1], v - pv[i - 1]);
  }
  q.projectedLengthRatio = std::clamp(projLen / lengthMm, 0.0, 1.0);

  // Downsample to <= 120 vertices for fast O(K^2) self-intersection detection.
  const std::size_t step = std::max<std::size_t>(1, curve.size() / 120);
  std::vector<double> su, sv;
  for (std::size_t i = 0; i < curve.size(); i += step) {
    su.push_back(pu[i]);
    sv.push_back(pv[i]);
  }
  if (su.size() < 2 || (curve.size() - 1) % step != 0) {
    su.push_back(pu.back());
    sv.push_back(pv.back());
  }

  auto segIntersect = [](double ax, double ay, double bx, double by,
                         double cx, double cy, double dx, double dy) -> bool {
    auto orient = [](double px, double py, double qx, double qy, double rx, double ry) {
      return (qx - px) * (ry - py) - (qy - py) * (rx - px);
    };
    const double o1 = orient(ax, ay, bx, by, cx, cy);
    const double o2 = orient(ax, ay, bx, by, dx, dy);
    const double o3 = orient(cx, cy, dx, dy, ax, ay);
    const double o4 = orient(cx, cy, dx, dy, bx, by);
    return (o1 * o2 < -1e-6) && (o3 * o4 < -1e-6);
  };

  int crossings = 0;
  const std::size_t m = su.size();
  for (std::size_t i = 0; i + 1 < m; ++i) {
    for (std::size_t j = i + 2; j + 1 < m; ++j) {
      if (segIntersect(su[i], sv[i], su[i + 1], sv[i + 1],
                       su[j], sv[j], su[j + 1], sv[j + 1])) {
        ++crossings;
      }
    }
  }
  q.selfIntersections = crossings;
  q.heavyOverlap = (q.projectedLengthRatio < 0.55) || (crossings >= 2);
  return q;
}

}  // namespace pet::cpr
