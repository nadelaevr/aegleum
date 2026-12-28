#include "synthetic_volume.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace pet {
namespace {

constexpr int kCtAxialSize = 512;
constexpr int kPetAxialSize = 128;
constexpr int kSlices = 400;
constexpr double kCtSpacingXy = 360.0 / kCtAxialSize;
constexpr double kPetSpacingXy = 360.0 / kPetAxialSize;
constexpr double kSpacingZ = 1.25;
constexpr double kExtentXy = 180.0;
constexpr double kExtentZ = kSlices * kSpacingZ / 2.0;

inline double clamp(double v, double lo, double hi) {
  return std::max(lo, std::min(hi, v));
}

// Cheap deterministic noise in [-1, 1]; no sinf/rand on the hot path.
inline double noise(int x, int y, int z) {
  std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393u +
                    static_cast<std::uint32_t>(y) * 668265263u +
                    static_cast<std::uint32_t>(z) * 2147483647u;
  h = (h ^ (h >> 13)) * 1274126177u;
  h ^= h >> 16;
  return static_cast<double>(h & 0xffffu) / 32767.5 - 1.0;
}

inline bool insideEllipsoid(double x, double y, double z, double cx,
                            double cy, double cz, double rx, double ry,
                            double rz) {
  const double dx = (x - cx) / rx;
  const double dy = (y - cy) / ry;
  const double dz = (z - cz) / rz;
  return dx * dx + dy * dy + dz * dz <= 1.0;
}

double ctValue(double x, double y, double z) {
  const double body = (x * x) / (168.0 * 168.0) +
                      (y * y) / (118.0 * 118.0);
  if (body > 1.0) {
    return -1024.0;
  }

  double hu = 42.0 + 5.0 * noise(static_cast<int>(x * 4),
                                static_cast<int>(y * 4),
                                static_cast<int>(z * 4));

  // Lungs.
  if (insideEllipsoid(x, y, z, -62.0, 18.0, 35.0, 52.0, 66.0, 115.0) ||
      insideEllipsoid(x, y, z, 62.0, 18.0, 35.0, 52.0, 66.0, 115.0)) {
    hu = -780.0 + 18.0 * noise(static_cast<int>(x * 3),
                               static_cast<int>(y * 3),
                               static_cast<int>(z * 3));
  }

  // Liver and spleen.
  if (insideEllipsoid(x, y, z, -48.0, -38.0, -35.0, 62.0, 42.0, 58.0)) {
    hu = 58.0;
  }
  if (insideEllipsoid(x, y, z, 72.0, -22.0, -28.0, 30.0, 34.0, 48.0)) {
    hu = 52.0;
  }

  // Spine and ribs.
  if (insideEllipsoid(x, y, z, 0.0, -78.0, 0.0, 18.0, 18.0, 20.0)) {
    hu = 720.0;
  }
  const double ribPhase = std::fmod(z + 240.0, 24.0);
  if (body < 0.90 && ribPhase > 5.0 && ribPhase < 8.0 &&
      std::fabs(y) > 62.0) {
    hu = 680.0;
  }

  // Hyperdense lesion used by the PET hot spot.
  if (insideEllipsoid(x, y, z, 45.0, -10.0, 20.0, 17.0, 17.0, 17.0)) {
    hu = 68.0;
  }
  return hu;
}

double petValue(double x, double y, double z) {
  const double body = (x * x) / (170.0 * 170.0) +
                      (y * y) / (120.0 * 120.0);
  if (body > 1.0) {
    return 0.0;
  }

  const double dx = x - 45.0;
  const double dy = y + 10.0;
  const double dz = z - 20.0;
  const double lesion = 8.5 * std::exp(-(dx * dx + dy * dy + dz * dz) /
                                       (2.0 * 10.0 * 10.0));
  const double bx = x + 42.0;
  const double by = y - 28.0;
  const double bz = z + 38.0;
  const double second = 3.2 * std::exp(-(bx * bx + by * by + bz * bz) /
                                       (2.0 * 13.0 * 13.0));
  return 0.18 + lesion + second;
}

}  // namespace

int sliceCount(Plane) { return kSlices; }

std::string planeName(Plane plane) {
  switch (plane) {
    case Plane::Axial:
      return "axial";
    case Plane::Coronal:
      return "coronal";
    case Plane::Sagittal:
      return "sagittal";
  }
  throw std::invalid_argument("unknown plane");
}

SliceLayout layoutFor(const SliceRequest& request) {
  const int count = sliceCount(request.plane);
  if (request.index < 0 || request.index >= count) {
    throw std::out_of_range("slice index out of range");
  }

  const double z = -kExtentZ + request.index * kSpacingZ;
  SliceLayout layout{};
  layout.index = request.index;
  layout.spacingY = kSpacingZ;

  if (request.plane == Plane::Axial) {
    layout.width = request.modality == Modality::CT ? kCtAxialSize
                                                    : kPetAxialSize;
    layout.height = layout.width;
    layout.spacingX = request.modality == Modality::CT ? kCtSpacingXy
                                                       : kPetSpacingXy;
    layout.spacingY = layout.spacingX;
    layout.originX = -kExtentXy;
    layout.originY = -kExtentXy;
    layout.originZ = z;
    const double direction[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    std::copy(std::begin(direction), std::end(direction),
              std::begin(layout.direction));
    return layout;
  }

  layout.width = request.modality == Modality::CT ? kCtAxialSize
                                                  : kPetAxialSize;
  layout.height = kSlices;
  layout.spacingX = request.modality == Modality::CT ? kCtSpacingXy
                                                     : kPetSpacingXy;
  layout.originZ = -kExtentZ;
  if (request.plane == Plane::Coronal) {
    layout.originX = -kExtentXy;
    layout.originY = 0.0;
    const double direction[9] = {1, 0, 0, 0, 0, 1, 0, -1, 0};
    std::copy(std::begin(direction), std::end(direction),
              std::begin(layout.direction));
  } else {
    layout.originX = 0.0;
    layout.originY = -kExtentXy;
    const double direction[9] = {0, 1, 0, 0, 0, 1, 1, 0, 0};
    std::copy(std::begin(direction), std::end(direction),
              std::begin(layout.direction));
  }
  return layout;
}

std::vector<std::int16_t> makeCtSlice(const SliceRequest& request) {
  const SliceLayout layout = layoutFor(request);
  std::vector<std::int16_t> pixels(static_cast<std::size_t>(layout.width) *
                                   static_cast<std::size_t>(layout.height));
  const double fixedX = request.plane == Plane::Sagittal
                            ? -kExtentXy + request.index * kSpacingZ
                            : 0.0;
  const double fixedY = request.plane == Plane::Coronal
                            ? -kExtentXy + request.index * kSpacingZ
                            : 0.0;

  for (int row = 0; row < layout.height; ++row) {
    const double v = layout.originY + row * layout.spacingY;
    for (int col = 0; col < layout.width; ++col) {
      const double u = layout.originX + col * layout.spacingX;
      double x = u;
      double y = v;
      if (request.plane == Plane::Axial) {
        y = v;
      } else if (request.plane == Plane::Coronal) {
        x = u;
        y = fixedY;
        // v is Z; encode it in the third argument below.
      } else {
        x = fixedX;
        y = u;
      }
      const double z = request.plane == Plane::Axial ? layout.originZ : v;
      const double value = ctValue(x, y, z);
      pixels[static_cast<std::size_t>(row) * layout.width + col] =
          static_cast<std::int16_t>(clamp(value, -1024.0, 3071.0));
    }
  }
  return pixels;
}

std::vector<float> makePetSlice(const SliceRequest& request) {
  const SliceLayout layout = layoutFor(request);
  std::vector<float> pixels(static_cast<std::size_t>(layout.width) *
                            static_cast<std::size_t>(layout.height));
  const double fixedX = request.plane == Plane::Sagittal
                            ? -kExtentXy + request.index * kSpacingZ
                            : 0.0;
  const double fixedY = request.plane == Plane::Coronal
                            ? -kExtentXy + request.index * kSpacingZ
                            : 0.0;

  for (int row = 0; row < layout.height; ++row) {
    const double v = layout.originY + row * layout.spacingY;
    for (int col = 0; col < layout.width; ++col) {
      const double u = layout.originX + col * layout.spacingX;
      double x = u;
      double y = v;
      if (request.plane == Plane::Coronal) {
        x = u;
        y = fixedY;
      } else if (request.plane == Plane::Sagittal) {
        x = fixedX;
        y = u;
      }
      const double z = request.plane == Plane::Axial ? layout.originZ : v;
      pixels[static_cast<std::size_t>(row) * layout.width + col] =
          static_cast<float>(petValue(x, y, z));
    }
  }
  return pixels;
}

}  // namespace pet
