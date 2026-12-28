#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace pet {

enum class Modality { CT, PET };
enum class Plane { Axial, Coronal, Sagittal };

struct SliceLayout {
  int width;
  int height;
  int index;
  double spacingX;
  double spacingY;
  double originX;
  double originY;
  double originZ;
  double direction[9];
};

struct SliceRequest {
  Modality modality;
  Plane plane;
  int index;
};

SliceLayout layoutFor(const SliceRequest& request);
std::vector<std::int16_t> makeCtSlice(const SliceRequest& request);
std::vector<float> makePetSlice(const SliceRequest& request);
int sliceCount(Plane plane);
std::string planeName(Plane plane);

}  // namespace pet
