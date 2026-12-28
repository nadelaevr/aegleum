"""Генерирует небольшие сжатые DICOM-серии для тестов ядра.

Запуск (нужен интернет для пакетов, один раз при обновлении фикстур):

    uv run --with numpy --with imagecodecs --with pydicom python make_fixtures.py

Фикстуры маленькие (64x64, 3 среза) и лежат в репозитории, чтобы тесты шли
без внешних кодировщиков.
"""

from __future__ import annotations

import pathlib

import imagecodecs
import numpy as np
import pydicom
from pydicom.dataset import FileDataset, FileMetaDataset
from pydicom.encaps import encapsulate
from pydicom.uid import ExplicitVRLittleEndian

HERE = pathlib.Path(__file__).parent
SIZE = 64
SLICES = 3


def make_pixels(index: int) -> np.ndarray:
    """Гладкий градиент с текстурой: ошибки декодера на нём сразу видны."""
    y, x = np.mgrid[0:SIZE, 0:SIZE]
    base = (x * 7 + y * 11 + index * 3) % 900 - 200
    ripple = ((x // 4 + y // 4) % 2) * 40
    return (base + ripple).astype(np.int16)


def build(syntax: str, encode) -> None:
    name = {
        "1.2.840.10008.1.2.5": "rle",
        "1.2.840.10008.1.2.4.57": "jpeg_lossless",
        "1.2.840.10008.1.2.4.80": "jpegls",
        "1.2.840.10008.1.2.4.90": "jpeg2000",
    }[syntax]
    folder = HERE / f"compressed_{name}"
    folder.mkdir(parents=True, exist_ok=True)
    for index in range(SLICES):
        pixels = make_pixels(index)
        body: bytes = encode(pixels, index)
        ds = FileDataset(str(folder / f"slice{index}.dcm"), {}, file_meta=FileMetaDataset(),
                         preamble=b"\0" * 128)
        ds.file_meta.TransferSyntaxUID = syntax
        ds.file_meta.MediaStorageSOPClassUID = "1.2.840.10008.5.1.4.1.1.2"
        ds.file_meta.MediaStorageSOPInstanceUID = f"1.2.826.0.1.3680043.10.999.{index}"
        ds.SOPClassUID = "1.2.840.10008.5.1.4.1.1.2"
        ds.SOPInstanceUID = f"1.2.826.0.1.3680043.10.999.{index}"
        ds.Modality = "CT"
        ds.SeriesInstanceUID = "1.2.826.0.1.3680043.10.998"
        ds.SeriesDescription = f"COMPRESSED {name.upper()}"
        ds.StudyInstanceUID = "1.2.826.0.1.3680043.10.997"
        ds.InstanceNumber = index + 1
        ds.PatientName = "TEST^CODEC"
        ds.PatientID = "CODEC"
        ds.Rows = SIZE
        ds.Columns = SIZE
        ds.SamplesPerPixel = 1
        ds.PhotometricInterpretation = "MONOCHROME2"
        ds.BitsAllocated = 16
        ds.BitsStored = 16
        ds.HighBit = 15
        ds.PixelRepresentation = 1
        ds.RescaleSlope = 1
        ds.RescaleIntercept = 0
        ds.ImagePositionPatient = [0, 0, float(index) * 2.5]
        ds.ImageOrientationPatient = [1, 0, 0, 0, 1, 0]
        ds.SliceThickness = 2.5
        ds.PixelSpacing = [0.8, 0.8]
        ds.file_meta.TransferSyntaxUID = syntax
        ds.PixelData = encapsulate([body])
        ds["PixelData"].is_undefined_length = True
        ds.save_as(folder / f"slice{index}.dcm", enforce_file_format=True)
    print(f"{name}: {len(list(folder.iterdir()))} files")


def packbits(data: bytes) -> bytes:
    """Минимальный RLE (PackBits), как в DICOM RLE Lossless."""
    out = bytearray()
    i = 0
    n = len(data)
    while i < n:
        run = 1
        while i + run < n and run < 128 and data[i + run] == data[i]:
            run += 1
        if run > 1:
            out.append(257 - run)
            out.append(data[i])
            i += run
            continue
        start = i
        while i < n and i - start < 128:
            if i + 1 < n and data[i] == data[i + 1]:
                break
            i += 1
        out.append(i - start - 1)
        out.extend(data[start:i])
    return bytes(out)


def rle(pixels: np.ndarray, index: int) -> bytes:
    """DICOM RLE: заголовок 64 байта + по сегменту на каждый байт сэмпла."""
    del index
    values = pixels.astype(np.uint16).reshape(-1)
    high = packbits((values >> 8).astype(np.uint8).tobytes())
    low = packbits((values & 0xFF).astype(np.uint8).tobytes())
    # Заголовок: 4 байта — число сегментов, затем до 15 смещений по 4 байта.
    header = bytearray(64)
    header[0:4] = (2).to_bytes(4, "little")
    header[4:8] = (64).to_bytes(4, "little")
    header[8:12] = (64 + len(high)).to_bytes(4, "little")
    return bytes(header) + high + low


# Таблица под 16-битные разности: категорий 0..16, все коды длиной 5 бит.
# Стандартная таблица K.3 знает только 12 категорий и на 16 битах не работает.
_BITS = [0, 0, 0, 0, 17, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]
_VALUES = list(range(17))


def _huffman_codes() -> dict[int, tuple[int, int]]:
    codes: dict[int, tuple[int, int]] = {}
    code = 0
    index = 0
    for length, count in enumerate(_BITS, start=1):
        for _ in range(count):
            codes[_VALUES[index]] = (length, code)
            index += 1
            code += 1
        code <<= 1
    return codes


def _emit(value: int, category: int) -> int:
    """Биты значения для категории: отрицательные хранятся со сдвигом."""
    if category == 0:
        return 0
    return value if value >= 0 else value + (1 << category) - 1


def jpeg_lossless(pixels: np.ndarray, index: int) -> bytes:
    """JPEG Lossless (SOF3), предиктор 1: imagecodecs умеет только декодировать."""
    del index
    data = pixels.astype(np.int64)
    height, width = data.shape
    codes = _huffman_codes()
    out = bytearray(b"\xFF\xD8")
    out += b"\xFF\xC3" + (11).to_bytes(2, "big")
    out += bytes([16]) + height.to_bytes(2, "big") + width.to_bytes(2, "big") + bytes([1])
    out += bytes([1, 0x11, 0])
    bits = list(_BITS)
    out += b"\xFF\xC4" + (2 + 1 + 16 + len(_VALUES)).to_bytes(2, "big")
    out += bytes([0x00]) + bytes(bits) + bytes(_VALUES)
    out += b"\xFF\xDA" + (8).to_bytes(2, "big")
    out += bytes([1, 1, 0x00, 1, 0, 0])

    bit_buffer = 0
    bit_count = 0
    stream = bytearray()

    def put(value: int, count: int) -> None:
        nonlocal bit_buffer, bit_count
        bit_buffer = (bit_buffer << count) | (value & ((1 << count) - 1))
        bit_count += count
        while bit_count >= 8:
            bit_count -= 8
            byte = (bit_buffer >> bit_count) & 0xFF
            stream.append(byte)
            if byte == 0xFF:
                stream.append(0x00)
        bit_buffer &= (1 << bit_count) - 1

    for y in range(height):
        for x in range(width):
            sample = int(data[y, x])
            # T.81: самый первый сэмпл предсказывается от середины диапазона,
            # первый сэмпл каждой следующей строки — от соседа сверху.
            if x > 0:
                prediction = int(data[y, x - 1])
            elif y > 0:
                prediction = int(data[y - 1, x])
            else:
                prediction = 1 << 15
            diff = sample - prediction
            # T.81: разность — по модулю 2^16 в знаковом диапазоне
            # (-32768..32767). Для -32768 (SSSS=16) бит значения нет.
            diff = ((diff + 32768) % 65536) - 32768
            category = abs(diff).bit_length()
            length, code = codes[category]
            put(code, length)
            if category < 16:
                put(_emit(diff, category), category)
    if bit_count:
        put((1 << (8 - bit_count)) - 1, 8 - bit_count)
    out += stream + b"\xFF\xD9"
    return bytes(out)


def build_cat16() -> None:
    """JPEG Lossless с особым случаем SSSS=16: первый сэмпл 0 при
    предсказании 32768 даёт разность -32768, которая кодируется одним
    символом категории 16 без бит значения (так делают Philips MR)."""
    folder = HERE / "compressed_jpeg_lossless_cat16"
    folder.mkdir(parents=True, exist_ok=True)
    y, x = np.mgrid[0:SIZE, 0:SIZE]
    pixels = ((x * 3 + y * 5) % 500).astype(np.int16)
    pixels[0, 0] = 0
    body = jpeg_lossless(pixels, 0)
    ds = FileDataset(str(folder / "slice0.dcm"), {}, file_meta=FileMetaDataset(),
                     preamble=b"\0" * 128)
    ds.file_meta.TransferSyntaxUID = "1.2.840.10008.1.2.4.70"
    ds.file_meta.MediaStorageSOPClassUID = "1.2.840.10008.5.1.4.1.1.2"
    ds.file_meta.MediaStorageSOPInstanceUID = "1.2.826.0.1.3680043.10.996.0"
    ds.SOPClassUID = "1.2.840.10008.5.1.4.1.1.2"
    ds.SOPInstanceUID = "1.2.826.0.1.3680043.10.996.0"
    ds.Modality = "CT"
    ds.SeriesInstanceUID = "1.2.826.0.1.3680043.10.996"
    ds.SeriesDescription = "COMPRESSED JPEG LOSSLESS CAT16"
    ds.StudyInstanceUID = "1.2.826.0.1.3680043.10.995"
    ds.InstanceNumber = 1
    ds.PatientName = "TEST^CODEC"
    ds.PatientID = "CODEC"
    ds.Rows = SIZE
    ds.Columns = SIZE
    ds.SamplesPerPixel = 1
    ds.PhotometricInterpretation = "MONOCHROME2"
    ds.BitsAllocated = 16
    ds.BitsStored = 16
    ds.HighBit = 15
    ds.PixelRepresentation = 1
    ds.RescaleSlope = 1
    ds.RescaleIntercept = 0
    ds.ImagePositionPatient = [0, 0, 0]
    ds.ImageOrientationPatient = [1, 0, 0, 0, 1, 0]
    ds.SliceThickness = 2.5
    ds.PixelSpacing = [0.8, 0.8]
    ds.file_meta.TransferSyntaxUID = "1.2.840.10008.1.2.4.70"
    ds.PixelData = encapsulate([body])
    ds["PixelData"].is_undefined_length = True
    ds.save_as(folder / "slice0.dcm", enforce_file_format=True)
    with open(folder / "reference.txt", "w") as f:
        for yy in range(SIZE):
            for xx in range(SIZE):
                f.write(f"{xx} {yy} {int(pixels[yy, xx])}\n")
    print("jpeg_lossless_cat16: 1 file")


def jpegls(pixels: np.ndarray, index: int) -> bytes:
    del index
    return imagecodecs.jpegls_encode(pixels.astype(np.uint16))


def jpeg2000(pixels: np.ndarray, index: int) -> bytes:
    del index
    return imagecodecs.jpeg2k_encode(pixels.astype(np.uint16))


def build_baseline() -> None:
    """JPEG Baseline: 8-битные серые и цветные срезы (Photoshop-совместимый)."""
    siz = 64
    y, x = np.mgrid[0:siz, 0:siz]
    for name, samples, encode, photometric in [
        ("jpeg_baseline", [(x * 3 + y) % 200 + 20], lambda a: imagecodecs.jpeg8_encode(a), "MONOCHROME2"),
        (
            "jpeg_baseline_color",
            [((x * 4) % 256), ((y * 4) % 256), (((x + y) * 2) % 256)],
            lambda a: imagecodecs.jpeg8_encode(a, colorspace="ycbcr"),
            "YBR_FULL_422",
        ),
    ]:
        folder = HERE / f"compressed_{name}"
        folder.mkdir(parents=True, exist_ok=True)
        for index in range(1):
            if len(samples) == 1:
                data = samples[0].astype(np.uint8)
            else:
                data = np.stack(samples, axis=-1).astype(np.uint8)
            body = encode(data)
            ds = FileDataset(str(folder / f"slice{index}.dcm"), {}, file_meta=FileMetaDataset(),
                             preamble=b"\0" * 128)
            ds.file_meta.TransferSyntaxUID = "1.2.840.10008.1.2.4.50"
            ds.file_meta.MediaStorageSOPClassUID = "1.2.840.10008.5.1.4.1.1.7"
            ds.file_meta.MediaStorageSOPInstanceUID = f"1.2.826.0.1.3680043.10.996.{name}.{index}"
            ds.SOPClassUID = "1.2.840.10008.5.1.4.1.1.7"
            ds.SOPInstanceUID = f"1.2.826.0.1.3680043.10.996.{name}.{index}"
            ds.Modality = "OT"
            ds.SeriesInstanceUID = f"1.2.826.0.1.3680043.10.995.{name}"
            ds.SeriesDescription = f"BASELINE {name.upper()}"
            ds.StudyInstanceUID = "1.2.826.0.1.3680043.10.994"
            ds.InstanceNumber = index + 1
            ds.PatientName = "TEST^CODEC"
            ds.PatientID = "CODEC"
            ds.Rows = siz
            ds.Columns = siz
            ds.SamplesPerPixel = len(samples)
            ds.PhotometricInterpretation = photometric
            ds.BitsAllocated = 8
            ds.BitsStored = 8
            ds.HighBit = 7
            ds.PixelRepresentation = 0
            ds.ImagePositionPatient = [0, 0, 0]
            ds.ImageOrientationPatient = [1, 0, 0, 0, 1, 0]
            ds.SliceThickness = 2.5
            ds.PixelSpacing = [0.8, 0.8]
            ds.PixelData = encapsulate([body])
            ds["PixelData"].is_undefined_length = True
            ds.save_as(folder / f"slice{index}.dcm", enforce_file_format=True)
            # Эталон для C++-теста: независимый декодер (libjpeg через imagecodecs).
            # Обратное ДКП у разных реализаций расходится на ±1, поэтому тест
            # сравнивает с допуском, а не побитово.
            decoded = imagecodecs.jpeg8_decode(body)
            with open(folder / "reference.txt", "w", encoding="utf-8") as reference:
                for y in range(0, siz, 4):
                    for x in range(0, siz, 4):
                        if decoded.ndim == 3:
                            pixel = decoded[y, x]
                            reference.write(f"{x} {y} {int(pixel[0])} {int(pixel[1])} {int(pixel[2])}\n")
                        else:
                            reference.write(f"{x} {y} {int(decoded[y, x])}\n")
        print(f"{name}: {len(list(folder.iterdir()))} files")


def build_deflated() -> None:
    """Deflated Explicit VR LE: весь набор данных сжат zlib (DICOM .99)."""
    folder = HERE / "deflated_series"
    folder.mkdir(parents=True, exist_ok=True)
    for index in range(SLICES):
        pixels = make_pixels(index).astype(np.int16)
        ds = FileDataset(str(folder / f"slice{index}.dcm"), {}, file_meta=FileMetaDataset(),
                         preamble=b"\0" * 128)
        ds.file_meta.TransferSyntaxUID = "1.2.840.10008.1.2.1.99"
        ds.file_meta.MediaStorageSOPClassUID = "1.2.840.10008.5.1.4.1.1.2"
        ds.file_meta.MediaStorageSOPInstanceUID = f"1.2.826.0.1.3680043.10.993.{index}"
        ds.SOPClassUID = "1.2.840.10008.5.1.4.1.1.2"
        ds.SOPInstanceUID = f"1.2.826.0.1.3680043.10.993.{index}"
        ds.Modality = "CT"
        ds.SeriesInstanceUID = "1.2.826.0.1.3680043.10.992"
        ds.SeriesDescription = "DEFLATED EXPLICIT VR"
        ds.StudyInstanceUID = "1.2.826.0.1.3680043.10.991"
        ds.InstanceNumber = index + 1
        ds.PatientName = "TEST^DEFLATE"
        ds.PatientID = "DEFLATE"
        ds.Rows = SIZE
        ds.Columns = SIZE
        ds.SamplesPerPixel = 1
        ds.PhotometricInterpretation = "MONOCHROME2"
        ds.BitsAllocated = 16
        ds.BitsStored = 16
        ds.HighBit = 15
        ds.PixelRepresentation = 1
        ds.RescaleSlope = 1
        ds.RescaleIntercept = 0
        ds.ImagePositionPatient = [0, 0, float(index) * 2.5]
        ds.ImageOrientationPatient = [1, 0, 0, 0, 1, 0]
        ds.SliceThickness = 2.5
        ds.PixelSpacing = [0.8, 0.8]
        ds.PixelData = pixels.tobytes()
        ds.save_as(folder / f"slice{index}.dcm", enforce_file_format=True)
    print(f"deflated: {len(list(folder.iterdir()))} files")


if __name__ == "__main__":
    build("1.2.840.10008.1.2.5", rle)
    build("1.2.840.10008.1.2.4.57", jpeg_lossless)
    build_cat16()
    build("1.2.840.10008.1.2.4.80", jpegls)
    build("1.2.840.10008.1.2.4.90", jpeg2000)
    build_baseline()
    build_deflated()
