// Ориентация 3D-видов (MIP, VR, инверсия ПЭТ, проекция 3D-ножниц).
//
// Радиологический вид спереди (yaw = 0, pitch = 0): камера стоит перед
// пациентом, право пациента (печень) — слева на экране, лево пациента
// (селезёнка) — справа, голова — сверху, передняя поверхность ближе к камере.
// Проверяется на асимметричном фантоме при разных ориентациях среза DICOM,
// включая порядок срезов сверху вниз (k растёт к ногам).

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "pet/vr_render.hpp"
#include "volume_projection.hpp"
#include "../../native/src/trace_camera.hpp"

namespace {

int failures = 0;

void check(bool condition, const std::string& message) {
  if (!condition) {
    std::printf("FAIL: %s\n", message.c_str());
    ++failures;
  }
}

struct V3 {
  double x, y, z;
};

double dot(const V3& a, const double b[3]) { return a.x * b[0] + a.y * b[1] + a.z * b[2]; }

V3 cross(const double a[3], const double b[3]) {
  return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

constexpr int kN = 64;

// Значения фантома: тело 300, печень 3000, селезёнка 2000, таз 1500, голова 1000.
constexpr int kBody = 300;
constexpr int kLiver = 3000;
constexpr int kSpleen = 2000;
constexpr int kPelvis = 1500;
constexpr int kHead = 1000;

struct Orientation {
  const char* name;
  double row[3];
  double col[3];
};

struct Phantom {
  std::vector<std::int16_t> voxels;
  double liverIdx[3] = {0, 0, 0};
  double spleenIdx[3] = {0, 0, 0};
};

// Точка пациента (LPS, мм от центра объёма) -> непрерывный индекс вокселя.
void patientToIndex(const V3& p, const double row[3], const double col[3], const double nrm[3],
                    double out[3]) {
  out[0] = dot(p, row) + (kN - 1) * 0.5;
  out[1] = dot(p, col) + (kN - 1) * 0.5;
  out[2] = dot(p, nrm) + (kN - 1) * 0.5;
}

Phantom makePhantom(const double row[3], const double col[3], const double nrm[3]) {
  Phantom ph;
  ph.voxels.assign(static_cast<std::size_t>(kN) * kN * kN, 0);
  const V3 liver{-16.0, -12.0, 6.0};    // право-спереди, верх живота
  const V3 spleen{16.0, 10.0, 8.0};     // лево-сзади
  const V3 pelvis{0.0, -6.0, -22.0};    // низ
  const V3 head{0.0, 0.0, 26.0};        // верх
  patientToIndex(liver, row, col, nrm, ph.liverIdx);
  patientToIndex(spleen, row, col, nrm, ph.spleenIdx);
  for (int k = 0; k < kN; ++k) {
    for (int j = 0; j < kN; ++j) {
      for (int i = 0; i < kN; ++i) {
        // Пациентская координата вокселя.
        const double a = i - (kN - 1) * 0.5;
        const double b = j - (kN - 1) * 0.5;
        const double c = k - (kN - 1) * 0.5;
        const V3 p{row[0] * a + col[0] * b + nrm[0] * c, row[1] * a + col[1] * b + nrm[1] * c,
                   row[2] * a + col[2] * b + nrm[2] * c};
        int value = 0;
        // Тело: эллиптический цилиндр.
        if ((p.x * p.x) / (26.0 * 26.0) + (p.y * p.y) / (18.0 * 18.0) <= 1.0 && std::fabs(p.z) <= 30.0) {
          value = kBody;
        }
        auto near = [&](const V3& q, double r) {
          const double dx = p.x - q.x, dy = p.y - q.y, dz = p.z - q.z;
          return dx * dx + dy * dy + dz * dz <= r * r;
        };
        if (value != 0) {
          if (near(head, 4.0)) value = kHead;
          if (near(pelvis, 4.0)) value = kPelvis;
          if (near(spleen, 4.0)) value = kSpleen;
          if (near(liver, 5.0)) value = kLiver;
        }
        ph.voxels[(static_cast<std::size_t>(k) * kN + j) * kN + i] =
            static_cast<std::int16_t>(value);
      }
    }
  }
  return ph;
}

struct Centroid {
  double x = 0, y = 0;
  int count = 0;
};

Centroid centroidOf(const std::vector<std::uint8_t>& img, int w, int h, int lo, int hi) {
  Centroid c;
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const int v = img[static_cast<std::size_t>(y) * w + x];
      if (v >= lo && v <= hi) {
        c.x += x;
        c.y += y;
        ++c.count;
      }
    }
  }
  if (c.count > 0) {
    c.x /= c.count;
    c.y /= c.count;
  }
  return c;
}

}  // namespace

int main() {
  const Orientation orientations[] = {
      {"axial HFS, slices feet->head", {1, 0, 0}, {0, 1, 0}},
      {"axial, slices head->feet (k to inferior)", {-1, 0, 0}, {0, 1, 0}},
      {"axial, columns flipped", {1, 0, 0}, {0, -1, 0}},
      {"axial, rows and columns flipped", {-1, 0, 0}, {0, -1, 0}},
      {"sagittal", {0, 1, 0}, {0, 0, -1}},
      {"coronal", {1, 0, 0}, {0, 0, -1}},
  };

  for (const Orientation& o : orientations) {
    const V3 n = cross(o.row, o.col);
    const double nrm[3] = {n.x, n.y, n.z};
    const Phantom ph = makePhantom(o.row, o.col, nrm);
    const std::string tag = std::string("[") + o.name + "] ";

    pet::VolumeGeometry g;
    g.width = g.height = g.depth = kN;

    const int W = 128, H = 128;
    pet::MipParams mp;
    mp.width = W;
    mp.height = H;
    mp.yawDegrees = 0.0;
    mp.pitchDegrees = 0.0;
    mp.windowWidth = 4000.0;
    mp.windowLevel = 2000.0;  // 0 -> 0, 4000 -> 255
    for (int i = 0; i < 3; ++i) {
      mp.rowDirection[i] = o.row[i];
      mp.columnDirection[i] = o.col[i];
      mp.normalDirection[i] = nrm[i];
    }
    std::vector<std::uint8_t> mip;
    std::string err;
    check(pet::renderMip(ph.voxels.data(), g, mp, mip, err), tag + "renderMip: " + err);
    if (mip.size() != static_cast<std::size_t>(W) * H) continue;
    auto mapped = [&](int v) { return static_cast<int>(std::lround(v * 255.0 / 4000.0)); };

    const Centroid liver = centroidOf(mip, W, H, mapped(kLiver) - 3, 255);
    const Centroid spleen = centroidOf(mip, W, H, mapped(kSpleen) - 3, mapped(kSpleen) + 3);
    const Centroid head = centroidOf(mip, W, H, mapped(kHead) - 3, mapped(kHead) + 3);
    const Centroid pelvis = centroidOf(mip, W, H, mapped(kPelvis) - 3, mapped(kPelvis) + 3);
    check(liver.count > 0 && spleen.count > 0 && head.count > 0 && pelvis.count > 0,
          tag + "all landmarks visible in MIP");
    std::printf("%sliver x=%.1f spleen x=%.1f head y=%.1f pelvis y=%.1f\n", tag.c_str(), liver.x,
                spleen.x, head.y, pelvis.y);
    check(liver.x < W * 0.5 - 4.0, tag + "MIP anterior: liver (patient right) on LEFT of screen");
    check(spleen.x > W * 0.5 + 4.0, tag + "MIP anterior: spleen (patient left) on RIGHT of screen");
    check(head.y < H * 0.5 - 4.0, tag + "MIP anterior: head at TOP");
    check(pelvis.y > H * 0.5 + 4.0, tag + "MIP anterior: pelvis at BOTTOM");

    // Вид сзади (yaw = 180): печень справа на экране.
    pet::MipParams back = mp;
    back.yawDegrees = 180.0;
    std::vector<std::uint8_t> mipBack;
    check(pet::renderMip(ph.voxels.data(), g, back, mipBack, err), tag + "renderMip back");
    const Centroid liverBack = centroidOf(mipBack, W, H, mapped(kLiver) - 3, 255);
    check(liverBack.count > 0 && liverBack.x > W * 0.5 + 4.0,
          tag + "MIP posterior view: liver on RIGHT of screen");

    // Вид справа пациента (yaw = -90): камера справа, передняя поверхность
    // пациента справа на экране. Печень (спереди) правее селезёнки (сзади)?
    // Печень и селезёнка лежат на разных сторонах, вдоль луча они не
    // перекрываются по вертикали экрана — сравниваем горизонталь: печень
    // спереди -> правее центра, селезёнка сзади -> левее.
    pet::MipParams rightView = mp;
    rightView.yawDegrees = 90.0;
    std::vector<std::uint8_t> mipRight;
    check(pet::renderMip(ph.voxels.data(), g, rightView, mipRight, err), tag + "renderMip right");
    const Centroid liverRight = centroidOf(mipRight, W, H, mapped(kLiver) - 3, 255);
    const Centroid spleenRight = centroidOf(mipRight, W, H, mapped(kSpleen) - 3, mapped(kSpleen) + 3);
    check(liverRight.count > 0 && spleenRight.count > 0 && liverRight.x > spleenRight.x + 8.0,
          tag + "MIP right-lateral view: anterior (liver) to the right of posterior (spleen)");

    // VR: передняя половина тела яркая, задняя тусклая. При виде спереди
    // видна яркая передняя поверхность, если она ближе к камере.
    {
      std::vector<std::int16_t> vr = ph.voxels;
      for (int k = 0; k < kN; ++k) {
        for (int j = 0; j < kN; ++j) {
          for (int i = 0; i < kN; ++i) {
            const std::size_t idx = (static_cast<std::size_t>(k) * kN + j) * kN + i;
            if (vr[idx] == 0) continue;
            const double a = i - (kN - 1) * 0.5;
            const double b = j - (kN - 1) * 0.5;
            const double c = k - (kN - 1) * 0.5;
            const double py = o.row[1] * a + o.col[1] * b + nrm[1] * c;
            vr[idx] = static_cast<std::int16_t>(py < 0.0 ? 3000 : 1200);
          }
        }
      }
      pet::VrParams vp;
      vp.width = W;
      vp.height = H;
      vp.windowWidth = 3000.0;
      vp.windowLevel = 1500.0;
      vp.opacity = 1.0;
      vp.stepMm = 0.5;
      for (int i = 0; i < 3; ++i) {
        vp.rowDirection[i] = o.row[i];
        vp.columnDirection[i] = o.col[i];
        vp.normalDirection[i] = nrm[i];
      }
      std::vector<std::uint8_t> rgb;
      check(pet::renderVr(vr.data(), g, vp, rgb, err), tag + "renderVr: " + err);
      if (rgb.size() == static_cast<std::size_t>(W) * H * 3) {
        const std::size_t c = (static_cast<std::size_t>(H / 2) * W + W / 2) * 3;
        const int centre = rgb[c];
        std::printf("%sVR centre brightness %d\n", tag.c_str(), centre);
      }
      vp.yawDegrees = 180.0;
      std::vector<std::uint8_t> rgbBack;
      check(pet::renderVr(vr.data(), g, vp, rgbBack, err), tag + "renderVr back");
      if (rgbBack.size() == static_cast<std::size_t>(W) * H * 3) {
        const std::size_t c = (static_cast<std::size_t>(H / 2) * W + W / 2) * 3;
        std::printf("%sVR back centre brightness %d\n", tag.c_str(), (int)rgbBack[c]);
        check(rgbBack[c] < 150, tag + "VR posterior view shows dim POSTERIOR surface");
        const std::size_t cf = (static_cast<std::size_t>(H / 2) * W + W / 2) * 3;
        check(rgb[cf] >= rgbBack[c] + 8,
              tag + "VR anterior view shows bright ANTERIOR surface (front faces camera)");
      }
    }

    // GPU-камера (Windows D3D и Linux GL, общая trace_camera.hpp): пиксель
    // луча, проходящего через печень, совпадает с MIP.
    {
      pet_shader::TraceVolume tv;
      tv.width = tv.height = tv.depth = kN;
      for (int i = 0; i < 3; ++i) {
        tv.rowDirection[i] = o.row[i];
        tv.columnDirection[i] = o.col[i];
        tv.normalDirection[i] = nrm[i];
      }
      pet_shader::TraceView view;
      view.width = W;
      view.height = H;
      pet_shader::TraceParams tp{};
      check(pet_shader::buildTraceParams(tv, view, tp), tag + "buildTraceParams");
      const double d[3] = {ph.liverIdx[0] - tp.origin[0], ph.liverIdx[1] - tp.origin[1],
                           ph.liverIdx[2] - tp.origin[2]};
      const double rr = tp.rightStep[0] * tp.rightStep[0] + tp.rightStep[1] * tp.rightStep[1] +
                        tp.rightStep[2] * tp.rightStep[2];
      const double uu = tp.upStep[0] * tp.upStep[0] + tp.upStep[1] * tp.upStep[1] +
                        tp.upStep[2] * tp.upStep[2];
      const double gx = (d[0] * tp.rightStep[0] + d[1] * tp.rightStep[1] + d[2] * tp.rightStep[2]) / rr;
      const double gy = (d[0] * tp.upStep[0] + d[1] * tp.upStep[1] + d[2] * tp.upStep[2]) / uu;
      std::printf("%sGPU camera liver (%.1f, %.1f) vs MIP (%.1f, %.1f)\n", tag.c_str(), gx, gy,
                  liver.x, liver.y);
      check(std::fabs(gx - liver.x) < 2.5 && std::fabs(gy - liver.y) < 2.5 && gx < W * 0.5,
            tag + "GPU camera: liver on LEFT, matches CPU MIP pixel");
    }

    // 3D-ножницы: проекция вокселя печени совпадает с её положением в MIP.
    const pet::VrCutProjection proj =
        pet::buildVrCutProjection(kN, kN, kN, 1.0, 1.0, 1.0, o.row, o.col, nrm, 0.0, 0.0, 1.0, W, H);
    check(proj.valid, tag + "cut projection valid");
    float u = 0, v = 0;
    proj.projectVoxel(ph.liverIdx[0], ph.liverIdx[1], ph.liverIdx[2], u, v);
    const double liverPx = u * W - 0.5, liverPy = v * H - 0.5;
    std::printf("%sscissor liver (%.1f, %.1f) vs MIP (%.1f, %.1f)\n", tag.c_str(), liverPx, liverPy,
                liver.x, liver.y);
    check(std::fabs(liverPx - liver.x) < 2.5 && std::fabs(liverPy - liver.y) < 2.5,
          tag + "scissor projection of liver matches MIP pixel");
    check(liverPx < W * 0.5, tag + "scissor: liver projects to LEFT half");
    proj.projectVoxel(ph.spleenIdx[0], ph.spleenIdx[1], ph.spleenIdx[2], u, v);
    check(u * W > W * 0.5 && std::fabs(u * W - 0.5 - spleen.x) < 2.5,
          tag + "scissor: spleen projects to RIGHT half, matches MIP");
  }

  if (failures > 0) {
    std::printf("view3d_orientation_test: %d failures\n", failures);
    return 1;
  }
  std::printf("view3d_orientation_test: all checks passed\n");
  return 0;
}
