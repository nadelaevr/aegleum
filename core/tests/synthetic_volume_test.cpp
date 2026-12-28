#include "synthetic_volume.hpp"

#include <cassert>
#include <cmath>
#include <iostream>

int main() {
  using pet::Modality;
  using pet::Plane;
  using pet::SliceRequest;

  const SliceRequest ctAxial{Modality::CT, Plane::Axial, 200};
  const auto ct = pet::makeCtSlice(ctAxial);
  const auto layout = pet::layoutFor(ctAxial);
  assert(layout.width == 512);
  assert(layout.height == 512);
  assert(ct.size() == 512u * 512u);
  assert(ct.front() == -1024);
  assert(ct[(layout.height / 2) * layout.width + layout.width / 2] > -1024);

  const SliceRequest petAxial{Modality::PET, Plane::Axial, 200};
  const auto pet = pet::makePetSlice(petAxial);
  assert(pet.size() == 128u * 128u);
  assert(pet.front() == 0.0f);

  const SliceRequest coronal{Modality::CT, Plane::Coronal, 200};
  const auto coronalPixels = pet::makeCtSlice(coronal);
  assert(coronalPixels.size() == 512u * 400u);
  assert(std::fabs(pet::layoutFor(coronal).spacingY - 1.25) < 1e-9);

  const SliceRequest sagittal{Modality::PET, Plane::Sagittal, 200};
  const auto sagittalPixels = pet::makePetSlice(sagittal);
  assert(sagittalPixels.size() == 128u * 400u);

  std::cout << "synthetic volume tests passed\n";
  return 0;
}
