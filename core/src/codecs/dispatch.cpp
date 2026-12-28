#include <algorithm>
#include <cstdio>

#include "codec_internal.hpp"

namespace pet {
namespace {

const char* kRle = "1.2.840.10008.1.2.5";
const char* kJpegLossless = "1.2.840.10008.1.2.4.57";
const char* kJpegLosslessSv1 = "1.2.840.10008.1.2.4.70";
const char* kJpegLsLossless = "1.2.840.10008.1.2.4.80";
const char* kJpegLsNear = "1.2.840.10008.1.2.4.81";
const char* kJpeg2000 = "1.2.840.10008.1.2.4.90";
const char* kJpeg2000Ht = "1.2.840.10008.1.2.4.91";
const char* kJpeg8 = "1.2.840.10008.1.2.4.50";
const char* kJpeg12 = "1.2.840.10008.1.2.4.51";

}  // namespace

bool isCompressedSyntax(const std::string& transferSyntax) {
  return transferSyntax == kRle || transferSyntax == kJpegLossless ||
         transferSyntax == kJpegLosslessSv1 || transferSyntax == kJpegLsLossless ||
         transferSyntax == kJpegLsNear || transferSyntax == kJpeg2000 ||
         transferSyntax == kJpeg2000Ht || transferSyntax == kJpeg8 || transferSyntax == kJpeg12;
}

bool isSupportedCompressedSyntax(const std::string& transferSyntax) {
  return transferSyntax == kRle || transferSyntax == kJpegLossless ||
         transferSyntax == kJpegLosslessSv1 || transferSyntax == kJpegLsLossless ||
         transferSyntax == kJpeg2000 || transferSyntax == kJpeg2000Ht || transferSyntax == kJpeg8 ||
         transferSyntax == kJpeg12;
}

bool decodeCompressedFrame(const std::string& transferSyntax, const std::uint8_t* data,
                           std::size_t size, int rows, int columns, int bitsAllocated,
                           int bitsStored, int pixelRepresentation, CodecImage& image,
                           std::size_t& consumed, std::string& error) {
  consumed = size;
  if (transferSyntax == kRle) {
    return decodeRleFrame(data, size, rows, columns, bitsAllocated, 1, image, error);
  }
  if (transferSyntax == kJpegLossless || transferSyntax == kJpegLosslessSv1) {
    return decodeJpegLosslessFrame(data, size, rows, columns, bitsAllocated, bitsStored, image,
                                   consumed, error);
  }
  if (transferSyntax == kJpegLsLossless || transferSyntax == kJpegLsNear) {
    return decodeJpegLsFrame(data, size, rows, columns, bitsAllocated, bitsStored, image, consumed,
                             error);
  }
  if (transferSyntax == kJpeg8 || transferSyntax == kJpeg12) {
    return decodeJpegBaselineFrame(data, size, bitsAllocated, image, consumed, error);
  }
  if (transferSyntax == kJpeg2000 || transferSyntax == kJpeg2000Ht) {
    return decodeJpeg2000Frame(data, size, rows, columns, bitsAllocated, bitsStored, image,
                               consumed, error);
  }
  error = "compressed pixel data is not supported yet (" + transferSyntax + ")";
  return false;
}

}  // namespace pet
