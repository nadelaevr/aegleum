// JPEG 2000 (DICOM 1.2.840.10008.1.2.4.90/.91) через OpenJPEG.
//
// JPEG 2000 — вейвлеты плюс арифметическое кодирование; писать это с нуля
// смысла нет, поэтому библиотека вендорена в third_party/openjpeg (BSD-2).
// DICOM хранит «сырой» J2K-кодопоток (не JP2-контейнер), поэтому основной
// декодер — OPJ_CODEC_J2K, а JP2 пробуется как запасной вариант.

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "codec_internal.hpp"
#include "openjpeg.h"

namespace pet {
namespace {

struct MemoryStream {
  const std::uint8_t* data = nullptr;
  std::size_t size = 0;
  std::size_t offset = 0;
  std::string error;
};

OPJ_SIZE_T readCallback(void* buffer, OPJ_SIZE_T count, void* user) {
  auto* stream = static_cast<MemoryStream*>(user);
  if (stream->offset >= stream->size) return static_cast<OPJ_SIZE_T>(-1);
  const std::size_t available = stream->size - stream->offset;
  const std::size_t take = std::min<std::size_t>(count, available);
  std::memcpy(buffer, stream->data + stream->offset, take);
  stream->offset += take;
  return take;
}

OPJ_OFF_T skipCallback(OPJ_OFF_T count, void* user) {
  auto* stream = static_cast<MemoryStream*>(user);
  if (count < 0) return -1;
  stream->offset = std::min<std::size_t>(stream->offset + static_cast<std::size_t>(count),
                                         stream->size);
  return count;
}

OPJ_BOOL seekCallback(OPJ_OFF_T position, void* user) {
  auto* stream = static_cast<MemoryStream*>(user);
  if (position < 0 || static_cast<std::size_t>(position) > stream->size) return OPJ_FALSE;
  stream->offset = static_cast<std::size_t>(position);
  return OPJ_TRUE;
}

void messageCallback(const char* message, void* user) {
  auto* stream = static_cast<MemoryStream*>(user);
  if (stream != nullptr && message != nullptr && stream->error.size() < 400) {
    stream->error += message;
  }
}

void silentCallback(const char*, void*) {}

bool decodeWithCodec(OPJ_CODEC_FORMAT format, MemoryStream& stream, CodecImage& image,
                     std::string& error) {
  stream.offset = 0;
  stream.error.clear();
  opj_dparameters_t parameters;
  opj_set_default_decoder_parameters(&parameters);
  parameters.flags |= OPJ_DPARAMETERS_IGNORE_PCLR_CMAP_CDEF_FLAG;

  opj_codec_t* codec = opj_create_decompress(format);
  if (codec == nullptr) {
    error = "JPEG 2000: cannot create decoder";
    return false;
  }
  opj_set_info_handler(codec, silentCallback, nullptr);
  opj_set_warning_handler(codec, messageCallback, &stream);
  opj_set_error_handler(codec, messageCallback, &stream);
  if (!opj_setup_decoder(codec, &parameters)) {
    opj_destroy_codec(codec);
    error = "JPEG 2000: decoder setup failed";
    return false;
  }

  opj_stream_t* source = opj_stream_default_create(OPJ_TRUE);
  if (source == nullptr) {
    opj_destroy_codec(codec);
    error = "JPEG 2000: cannot create stream";
    return false;
  }
  opj_stream_set_user_data(source, &stream, nullptr);
  opj_stream_set_user_data_length(source, stream.size);
  opj_stream_set_read_function(source, readCallback);
  opj_stream_set_skip_function(source, skipCallback);
  opj_stream_set_seek_function(source, seekCallback);

  opj_image_t* decoded = nullptr;
  bool ok = opj_read_header(source, codec, &decoded) == OPJ_TRUE &&
            opj_decode(codec, source, decoded) == OPJ_TRUE &&
            opj_end_decompress(codec, source) == OPJ_TRUE;
  if (!ok || decoded == nullptr || decoded->numcomps < 1) {
    if (decoded != nullptr) opj_image_destroy(decoded);
    opj_stream_destroy(source);
    opj_destroy_codec(codec);
    error = stream.error.empty() ? "JPEG 2000: cannot decode the codestream" : stream.error;
    return false;
  }

  const opj_image_comp_t& component = decoded->comps[0];
  const std::size_t count =
      static_cast<std::size_t>(component.w) * static_cast<std::size_t>(component.h);
  image.width = static_cast<int>(component.w);
  image.height = static_cast<int>(component.h);
  image.bitsPerSample = static_cast<int>(component.prec);
  image.samples.resize(count);
  for (std::size_t i = 0; i < count; ++i) {
    // Декодер отдаёт значения со знаком для signed-компонент; приводим к
    // битовому шаблону, как у несжатых пикселей DICOM.
    image.samples[i] = static_cast<std::int32_t>(component.data[i]);
    if (image.bitsPerSample > 0 && image.bitsPerSample < 32) {
      image.samples[i] &= (1 << image.bitsPerSample) - 1;
    }
  }
  opj_image_destroy(decoded);
  opj_stream_destroy(source);
  opj_destroy_codec(codec);
  return true;
}

}  // namespace

bool decodeJpeg2000Frame(const std::uint8_t* data, std::size_t size, int rows, int columns,
                         int bitsAllocated, int bitsStored, CodecImage& image,
                         std::size_t& consumed, std::string& error) {
  (void)bitsAllocated;
  (void)bitsStored;
  consumed = size;
  MemoryStream stream{data, size, 0, {}};
  if (!decodeWithCodec(OPJ_CODEC_J2K, stream, image, error)) {
    // Некоторые производители заворачивают кодопоток в JP2-контейнер.
    MemoryStream fallback{data, size, 0, {}};
    CodecImage second;
    std::string secondError;
    if (!decodeWithCodec(OPJ_CODEC_JP2, fallback, second, secondError)) {
      return false;
    }
    image = std::move(second);
  }
  if (rows > 0 && columns > 0 && (image.width != columns || image.height != rows)) {
    error = "JPEG 2000: frame size does not match the DICOM header";
    return false;
  }
  return true;
}

}  // namespace pet
