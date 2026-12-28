"""Готовит тестовые серии во всех сжатых синтаксисах DICOM.

Нужно, чтобы прогнать вьюер на настоящих файлах, а не только на юнит-тестах:
каждая серия — один и тот же фантом головы, закодированный разными
транспортными синтаксисами. Несовпадение картинок между папками сразу видно.

    uv run --with numpy --with imagecodecs --with pydicom python make_series.py <папка>
"""

from __future__ import annotations

import pathlib
import subprocess
import sys

import imagecodecs
import numpy as np
import pydicom
from pydicom.dataset import FileDataset, FileMetaDataset
from pydicom.encaps import encapsulate
from pydicom.uid import ExplicitVRLittleEndian

SLICES = int(__import__("os").environ.get("SERIES_SLICES", "32"))
SIZE = int(__import__("os").environ.get("SERIES_SIZE", "192"))


def phantom(index: int) -> np.ndarray:
    """Простое подобие аксиального среза головы: череп, мозг, желудочки."""
    y, x = np.mgrid[0:SIZE, 0:SIZE].astype(np.float64)
    cx = cy = SIZE / 2.0
    r = np.hypot(x - cx, y - cy) / (SIZE / 2.0)
    image = np.full((SIZE, SIZE), -1000.0)  # воздух
    head = r < 0.82
    image[head] = 40.0                      # мягкие ткани
    skull = (r > 0.74) & (r < 0.82)
    image[skull] = 900.0                    # кость
    brain = r < 0.70
    image[brain] = 35.0
    # Желудочки — два светлых пятна ближе к центру.
    for sign in (-1, 1):
        ventricle = ((x - (cx + 18 * sign)) / 16.0) ** 2 + ((y - cy) / 26.0) ** 2 < 1.0
        image[ventricle] = 10.0
    # Очаг: меняется от среза к срезу, чтобы проверить порядок срезов.
    lesion_y = cy - 40 + index * 2
    lesion = ((x - cx - 30) / 12.0) ** 2 + ((y - lesion_y) / 12.0) ** 2 < 1.0
    image[lesion] = 120.0
    return np.clip(image, -1000, 1400).astype(np.int16)


def base_dataset(index: int, syntax: str, series_uid: str) -> FileDataset:
    meta = FileMetaDataset()
    meta.MediaStorageSOPClassUID = "1.2.840.10008.5.1.4.1.1.2"   # CT
    meta.MediaStorageSOPInstanceUID = f"{series_uid}.{index}"
    meta.TransferSyntaxUID = syntax
    meta.ImplementationClassUID = "1.2.826.0.1.3680043.8.498.1"
    ds = FileDataset("", {}, file_meta=meta, preamble=b"\0" * 128)
    ds.SOPClassUID = meta.MediaStorageSOPClassUID
    ds.SOPInstanceUID = meta.MediaStorageSOPInstanceUID
    ds.Modality = "CT"
    ds.PatientName = "PHANTOM^COMPRESSED"
    ds.PatientID = "PHANTOM"
    ds.SeriesDescription = f"PHANTOM {syntax}"
    ds.StudyInstanceUID = series_uid.rsplit(".", 1)[0]
    ds.SeriesInstanceUID = series_uid
    ds.FrameOfReferenceUID = series_uid + ".1"
    ds.InstanceNumber = index + 1
    ds.ImagePositionPatient = [-96.0, -96.0, float(index) * 2.0]
    ds.ImageOrientationPatient = [1.0, 0.0, 0.0, 0.0, 1.0, 0.0]
    ds.PixelSpacing = [1.0, 1.0]
    ds.SliceThickness = 2.0
    ds.SamplesPerPixel = 1
    ds.PhotometricInterpretation = "MONOCHROME2"
    ds.Rows = SIZE
    ds.Columns = SIZE
    ds.BitsAllocated = 16
    ds.BitsStored = 12
    ds.HighBit = 11
    ds.PixelRepresentation = 1
    ds.RescaleIntercept = 0
    ds.RescaleSlope = 1
    return ds


def write_plain(ds: FileDataset, pixels: np.ndarray, path: pathlib.Path) -> None:
    ds.file_meta.TransferSyntaxUID = ExplicitVRLittleEndian
    ds.is_little_endian = True
    ds.is_implicit_VR = False
    ds.PixelData = pixels.astype("<i2").tobytes()
    ds.save_as(path, enforce_file_format=True)


def write_encapsulated(ds: FileDataset, frames: list[bytes], path: pathlib.Path) -> None:
    ds.PixelData = encapsulate(frames)
    ds["PixelData"].is_undefined_length = True
    ds.save_as(path, enforce_file_format=True)


def packbits(data: bytes) -> bytes:
    """PackBits, как в DICOM RLE Lossless."""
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


def rle(pixels: np.ndarray) -> bytes:
    """DICOM RLE: заголовок 64 байта и по сегменту на каждый байт сэмпла."""
    values = pixels.astype(np.uint16).reshape(-1)
    high = packbits((values >> 8).astype(np.uint8).tobytes())
    low = packbits((values & 0xFF).astype(np.uint8).tobytes())
    header = bytearray(64)
    header[0:4] = (2).to_bytes(4, "little")
    header[4:8] = (64).to_bytes(4, "little")
    header[8:12] = (64 + len(high)).to_bytes(4, "little")
    return bytes(header) + high + low


def jpeg_lossless(pixels: np.ndarray) -> bytes:
    # Своя кодировка: JPEG lossless (SOF3), первый сэмпл строки — от 32768.
    height, width = pixels.shape
    data = pixels.astype(np.int32)
    out = bytearray()
    bits = []

    def emit(value: int, count: int) -> None:
        for shift in range(count - 1, -1, -1):
            bits.append((value >> shift) & 1)

    out += b"\xff\xd8"                                     # SOI
    out += b"\xff\xc3"                                     # SOF3
    out += (11).to_bytes(2, "big")
    out += bytes([16, height >> 8, height & 0xFF, width >> 8, width & 0xFF, 1])
    out += bytes([1, 0x11, 0])                             # 16 бит, канал 1, без субсэмплинга
    out += b"\xff\xc4"                                     # DHT
    lengths = [0, 0, 0, 0, 17, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]
    table = bytes(lengths) + bytes(range(17))
    out += (2 + 1 + len(table)).to_bytes(2, "big")
    out += bytes([0x00]) + table
    out += b"\xff\xda"                                     # SOS
    out += (8).to_bytes(2, "big")
    out += bytes([1, 0x01, 0x00, 1, 0, 0])
    for y in range(height):
        for x in range(width):
            sample = int(data[y, x])
            # T.81, предиктор 1: слева; для первого сэмпла строки — сверху;
            # для самого первого — половина диапазона.
            if x > 0:
                prediction = int(data[y, x - 1])
            elif y > 0:
                prediction = int(data[y - 1, x])
            else:
                prediction = 32768
            difference = sample - prediction
            magnitude = abs(difference)
            category = int(magnitude).bit_length()
            emit(category, 5)                              # код категории: 5 бит
            if category > 0:
                value = difference if difference >= 0 else difference + (1 << category) - 1
                emit(value, category)
    while len(bits) % 8:
        bits.append(1)                                     # набивка единицами
    for i in range(0, len(bits), 8):
        byte = 0
        for bit in bits[i:i + 8]:
            byte = (byte << 1) | bit
        out.append(byte)
        if byte == 0xFF:
            out.append(0x00)                               # byte stuffing
    out += b"\xff\xd9"
    return bytes(out)


def main() -> None:
    root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "series")
    if len(sys.argv) > 2:
        global SLICES
        SLICES = int(sys.argv[2])
    root.mkdir(parents=True, exist_ok=True)
    uid_base = "1.2.826.0.1.3680043.8.498.900"

    variants: dict[str, str] = {
        "plain": ExplicitVRLittleEndian,
        "plain8": ExplicitVRLittleEndian,
        "rle": "1.2.840.10008.1.2.5",
        "jpeg_lossless": "1.2.840.10008.1.2.4.57",
        "jpegls": "1.2.840.10008.1.2.4.80",
        "jpeg2000": "1.2.840.10008.1.2.4.90",
        "jpeg_baseline": "1.2.840.10008.1.2.4.50",
        "deflated": "1.2.840.10008.1.2.1.99",
    }

    for name, syntax in variants.items():
        folder = root / name
        folder.mkdir(exist_ok=True)
        series_uid = f"{uid_base}.{list(variants).index(name) + 1}"
        for index in range(SLICES):
            pixels = phantom(index)
            ds = base_dataset(index, syntax, series_uid)
            path = folder / f"slice{index:03d}.dcm"
            if name == "plain":
                write_plain(ds, pixels, path)
            elif name == "plain8":
                # Эталон для JPEG Baseline: те же 8-битные значения, но без сжатия.
                scaled = np.clip((pixels.astype(np.float64) + 1024.0) / 4096.0 * 255.0, 0,
                                 255).astype(np.uint8)
                ds.BitsAllocated = 8
                ds.BitsStored = 8
                ds.HighBit = 7
                ds.PixelRepresentation = 0
                ds.RescaleIntercept = -1024
                ds.RescaleSlope = 4096.0 / 255.0
                ds.PixelData = scaled.tobytes()
                ds.save_as(path, enforce_file_format=True)
            elif name == "deflated":
                ds.file_meta.TransferSyntaxUID = syntax
                ds.is_little_endian = True
                ds.is_implicit_VR = False
                ds.PixelData = pixels.astype("<i2").tobytes()
                # pydicom сам сожмёт поток при указанном Deflated Explicit VR.
                ds.save_as(path, enforce_file_format=True)
            else:
                ds.file_meta.TransferSyntaxUID = syntax
                ds.is_little_endian = True
                ds.is_implicit_VR = False
                # Значения в файле хранятся без знака с ручным смещением, как в
                # настоящих КТ: HU = stored - 1024.
                stored = (pixels.astype(np.int32) + 1024).astype(np.uint16)
                ds.PixelRepresentation = 0
                ds.RescaleIntercept = -1024
                ds.RescaleSlope = 1
                if name == "rle":
                    frame = rle(stored)
                elif name == "jpeg_lossless":
                    frame = jpeg_lossless(stored)
                elif name == "jpegls":
                    frame = imagecodecs.jpegls_encode(stored)
                elif name == "jpeg2000":
                    frame = imagecodecs.jpeg2k_encode(stored)
                else:
                    # Baseline: 8 бит на сэмпл, поэтому шкала сжимается в 0..255.
                    scaled = np.clip((pixels.astype(np.float64) + 1024.0) / 4096.0 * 255.0, 0, 255)
                    ds.BitsAllocated = 8
                    ds.BitsStored = 8
                    ds.HighBit = 7
                    ds.RescaleIntercept = -1024
                    ds.RescaleSlope = 4096.0 / 255.0
                    # Качество 95: артефакты ДКП не должны маскировать ошибки декодера.
                    frame = imagecodecs.jpeg8_encode(scaled.astype(np.uint8), level=95)
                    ds.SamplesPerPixel = 1
                write_encapsulated(ds, [frame], path)
        count = len(list(folder.glob("*.dcm")))
        print(f"{name}: {count} файлов, {sum(f.stat().st_size for f in folder.glob('*.dcm')) // 1024} КБ")


if __name__ == "__main__":
    main()
