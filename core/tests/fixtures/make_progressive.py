"""Фикстура прогрессивного JPEG: DICOM с SOF2 внутри.

Pillow умеет писать прогрессивный JPEG, а pydicom — заворачивать его в DICOM.
Рядом с файлом кладётся эталон: то, что вернул сам Pillow при чтении. Тест
сравнивает с ним наш декодер (расхождение — только от обратного ДКП).

    uv run --with numpy --with pillow --with pydicom python make_progressive.py
"""

import io
import pathlib

import numpy as np
import pydicom
from PIL import Image
from pydicom.dataset import FileDataset, FileMetaDataset
from pydicom.encaps import encapsulate
from pydicom.uid import JPEGBaseline8Bit

HERE = pathlib.Path(__file__).parent
OUT = HERE / "progressive_series"
SIZE = 64

def pixels() -> np.ndarray:
    y, x = np.mgrid[0:SIZE, 0:SIZE]
    value = (x * 3 + y * 5) % 200 + 20
    value = value + ((x // 8 + y // 8) % 2) * 25
    return np.clip(value, 0, 255).astype(np.uint8)

def main() -> None:
    OUT.mkdir(exist_ok=True)
    data = pixels()
    image = Image.fromarray(data, mode="L")
    buffer = io.BytesIO()
    image.save(buffer, format="JPEG", quality=90, progressive=True)
    jpeg = buffer.getvalue()
    expected = np.asarray(Image.open(io.BytesIO(jpeg)).convert("L"), dtype=np.uint8)
    (OUT / "expected.raw").write_bytes(expected.tobytes())

    for index in range(3):
        meta = FileMetaDataset()
        meta.MediaStorageSOPClassUID = "1.2.840.10008.5.1.4.1.1.2"
        meta.MediaStorageSOPInstanceUID = f"1.2.3.4.5.6.7.8.{index}"
        meta.TransferSyntaxUID = JPEGBaseline8Bit
        dataset = FileDataset(str(OUT / f"slice{index}.dcm"), {}, file_meta=meta, preamble=b"\0" * 128)
        dataset.SOPClassUID = meta.MediaStorageSOPClassUID
        dataset.SOPInstanceUID = meta.MediaStorageSOPInstanceUID
        dataset.Modality = "OT"
        dataset.SeriesInstanceUID = "1.2.3.4.5.6.7.8"
        dataset.StudyInstanceUID = "1.2.3.4.5.6.7"
        dataset.SeriesDescription = "PROGRESSIVE"
        dataset.InstanceNumber = index + 1
        dataset.ImagePositionPatient = [0.0, 0.0, float(index)]
        dataset.ImageOrientationPatient = [1.0, 0.0, 0.0, 0.0, 1.0, 0.0]
        dataset.PixelSpacing = [1.0, 1.0]
        dataset.Rows = SIZE
        dataset.Columns = SIZE
        dataset.SamplesPerPixel = 1
        dataset.PhotometricInterpretation = "MONOCHROME2"
        dataset.BitsAllocated = 8
        dataset.BitsStored = 8
        dataset.HighBit = 7
        dataset.PixelRepresentation = 0
        dataset.PixelData = encapsulate([jpeg])
        dataset["PixelData"].is_undefined_length = True
        dataset.save_as(OUT / f"slice{index}.dcm", enforce_file_format=True)
    print("progressive fixtures:", sorted(p.name for p in OUT.iterdir()))

if __name__ == "__main__":
    main()
