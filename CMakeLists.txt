cmake_minimum_required(VERSION 3.20)
project(aegleum VERSION 1.4.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(pet_core
  core/src/synthetic_volume.cpp
  core/src/dicom_series.cpp
  core/src/slice_report.cpp
  core/src/volume_projection.cpp
  core/src/volume_grid.cpp
  core/src/fusion.cpp
  core/src/inflate.cpp
  core/src/colour_map.cpp
  core/src/measurements.cpp
  core/src/pet_quant.cpp
  core/src/image_png.cpp
  core/src/voi_mask.cpp
  core/src/tool_host.cpp
  core/src/nifti.cpp
  core/src/dicom_net.cpp
  core/src/dicom_net_scp.cpp
  core/src/dicom_export.cpp
  core/src/zip_extract.cpp
)
target_include_directories(pet_core PUBLIC core/include)
target_link_libraries(pet_core PUBLIC Threads::Threads)

if(WIN32)
  target_link_libraries(pet_core PUBLIC ws2_32)
  target_compile_definitions(pet_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# JPEG-LS: CharLS (BSD-3) лежит в third_party, чтобы сборка не зависела от сети.
add_library(pet_charls OBJECT
  third_party/charls/src/charls_jpegls_decoder.cpp
  third_party/charls/src/charls_jpegls_encoder.cpp
  third_party/charls/src/golomb_lut.cpp
  third_party/charls/src/jpeg_stream_reader.cpp
  third_party/charls/src/jpeg_stream_writer.cpp
  third_party/charls/src/jpegls_error.cpp
  third_party/charls/src/make_scan_codec.cpp
  third_party/charls/src/quantization_lut.cpp
  third_party/charls/src/validate_spiff_header.cpp
  third_party/charls/src/version.cpp
)
target_include_directories(pet_charls PUBLIC third_party/charls/include third_party/charls/src)
# Без CHARLS_STATIC MSVC считает функции библиотеки dllimport и не даёт их
# определить в этой же сборке (C2491).
target_compile_definitions(pet_charls PUBLIC CHARLS_STATIC)

# JPEG 2000: OpenJPEG (BSD-2), тоже без сети при сборке.
file(GLOB PET_OPENJPEG_SOURCES third_party/openjpeg/*.c)
add_library(pet_openjpeg OBJECT ${PET_OPENJPEG_SOURCES})
target_include_directories(pet_openjpeg PUBLIC third_party/openjpeg)
target_compile_definitions(pet_openjpeg PUBLIC OPJ_STATIC)

# Декодеры сжатых синтаксисов DICOM: RLE, JPEG Lossless, JPEG-LS, JPEG 2000.
add_library(pet_codecs OBJECT
  core/src/codecs/rle.cpp
  core/src/codecs/jpeg_baseline.cpp
  core/src/codecs/jpeg_progressive.cpp
  core/src/codecs/jpeg_lossless.cpp
  core/src/codecs/jpegls.cpp
  core/src/codecs/jpeg2000.cpp
  core/src/codecs/dispatch.cpp
)
# include-каталоги зависимостей прописываем явно: через OBJECT-библиотеки
# usage requirements доезжают не во всех версиях CMake.
target_include_directories(pet_codecs PUBLIC core/include core/src/codecs
  third_party/openjpeg third_party/charls/include third_party/charls/src)
target_link_libraries(pet_codecs PUBLIC pet_charls)
target_link_libraries(pet_codecs PUBLIC pet_openjpeg)

target_sources(pet_core PRIVATE $<TARGET_OBJECTS:pet_charls> $<TARGET_OBJECTS:pet_openjpeg>
  $<TARGET_OBJECTS:pet_codecs>)

# Встроенные модули. По умолчанию OFF: базовая сборка — чистый просмотрщик без
# модулей, пользователь ставит нужные модули сам («Установить модуль…»).
# ON — персональная сборка с известными встроенными модулями (вшитые манифесты
# и адаптеры из packaging/, список известных модулей в панели «Модули»):
#   cmake -S . -B build -DAEGLEUM_BUNDLE_MODULES=ON
option(AEGLEUM_BUNDLE_MODULES "Embed known modules (personal build with bundled modules)" OFF)
if(AEGLEUM_BUNDLE_MODULES)
  message(STATUS "Aegleum: персональная сборка со встроенными модулями (AEGLEUM_BUNDLE_MODULES=ON)")
else()
  message(STATUS "Aegleum: базовая сборка без встроенных модулей")
endif()

# Нативный каркас: своё окно Win32 и отрисовка на Direct3D 11, без браузера.
option(PET_VIEWER_BUILD_NATIVE "Build the native Win32/Direct3D 11 viewer" ON)
if(WIN32 AND PET_VIEWER_BUILD_NATIVE)
  add_executable(pet-viewer-native WIN32 native/src/main.cpp native/src/aegleum.rc)
  target_compile_definitions(pet-viewer-native PRIVATE UNICODE _UNICODE)
  target_compile_definitions(pet-viewer-native PRIVATE AEGLEUM_BUNDLE_MODULES=$<IF:$<BOOL:${AEGLEUM_BUNDLE_MODULES}>,1,0>)
  target_link_libraries(pet-viewer-native PRIVATE pet_core d3d11 dxgi user32 gdi32 shell32
    comdlg32 comctl32 gdiplus ole32)
  target_link_libraries(pet-viewer-native PRIVATE winhttp)
  if(MINGW)
    target_link_options(pet-viewer-native PRIVATE -municode)
  endif()
endif()

# The same viewer, workspaces and commands on both platforms. GTK owns only
# desktop integration (window/input, dialogs, text); OpenGL owns the frame.
option(PET_VIEWER_BUILD_LINUX "Build the Linux GTK/OpenGL viewer" ON)
if(UNIX AND NOT APPLE AND PET_VIEWER_BUILD_LINUX)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(DESKTOP QUIET IMPORTED_TARGET gtk+-3.0>=3.22 epoxy)
  endif()
  if(TARGET PkgConfig::DESKTOP)
    add_executable(pet-viewer-linux native/src/main.cpp)
    target_include_directories(pet-viewer-linux PRIVATE linux/src)
    target_compile_definitions(pet-viewer-linux PRIVATE AEGLEUM_BUNDLE_MODULES=$<IF:$<BOOL:${AEGLEUM_BUNDLE_MODULES}>,1,0>)
    target_link_libraries(pet-viewer-linux PRIVATE pet_core PkgConfig::DESKTOP)
  else()
    message(STATUS "Linux viewer skipped: install pkg-config, libgtk-3-dev and libepoxy-dev")
  endif()
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(synthetic_volume_test core/tests/synthetic_volume_test.cpp)
  target_link_libraries(synthetic_volume_test PRIVATE pet_core)
  add_test(NAME synthetic_volume_test COMMAND synthetic_volume_test)

  add_executable(dicom_series_test core/tests/dicom_series_test.cpp)

  add_executable(series_selection_test core/tests/series_selection_test.cpp)
  add_executable(dicom_export_test core/tests/dicom_export_test.cpp)
  target_link_libraries(dicom_export_test PRIVATE pet_core)
  add_test(NAME dicom_export_test COMMAND dicom_export_test)

  add_executable(dicom_net_test core/tests/dicom_net_test.cpp)
  target_link_libraries(dicom_net_test PRIVATE pet_core)
  add_test(NAME dicom_net_test COMMAND dicom_net_test)

  target_link_libraries(series_selection_test PRIVATE pet_core)
  add_test(NAME series_selection_test COMMAND series_selection_test)
  target_link_libraries(dicom_series_test PRIVATE pet_core)
  target_compile_definitions(dicom_series_test PRIVATE
    FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/core/tests/fixtures")
  add_test(NAME dicom_series_test COMMAND dicom_series_test)

  add_executable(slice_report_test core/tests/slice_report_test.cpp)
  target_link_libraries(slice_report_test PRIVATE pet_core)
  add_test(NAME slice_report_test COMMAND slice_report_test)

  add_executable(measurements_test core/tests/measurements_test.cpp)
  target_link_libraries(measurements_test PRIVATE pet_core)
  add_test(NAME measurements_test COMMAND measurements_test)

  add_executable(cpr_math_test core/tests/cpr_math_test.cpp)
  target_link_libraries(cpr_math_test PRIVATE pet_core)
  add_test(NAME cpr_math_test COMMAND cpr_math_test)

  add_executable(vessel_track_test core/tests/vessel_track_test.cpp)
  target_link_libraries(vessel_track_test PRIVATE pet_core)
  add_test(NAME vessel_track_test COMMAND vessel_track_test)

  add_executable(ct_sculpt_test core/tests/ct_sculpt_test.cpp)
  target_link_libraries(ct_sculpt_test PRIVATE pet_core)
  add_test(NAME ct_sculpt_test COMMAND ct_sculpt_test)

  add_executable(vessel_stenosis_test core/tests/vessel_stenosis_test.cpp)
  target_link_libraries(vessel_stenosis_test PRIVATE pet_core)
  add_test(NAME vessel_stenosis_test COMMAND vessel_stenosis_test)

  add_executable(vr_render_test core/tests/vr_render_test.cpp)
  target_link_libraries(vr_render_test PRIVATE pet_core)
  add_test(NAME vr_render_test COMMAND vr_render_test)

  add_executable(mr_skull_strip_test core/tests/mr_skull_strip_test.cpp)
  target_link_libraries(mr_skull_strip_test PRIVATE pet_core)
  add_test(NAME mr_skull_strip_test COMMAND mr_skull_strip_test)

  add_executable(annotations_test core/tests/annotations_test.cpp)
  target_link_libraries(annotations_test PRIVATE pet_core)
  add_test(NAME annotations_test COMMAND annotations_test)

  add_executable(voi_mask_test core/tests/voi_mask_test.cpp)
  target_link_libraries(voi_mask_test PRIVATE pet_core)
  add_test(NAME voi_mask_test COMMAND voi_mask_test)

  add_executable(tool_host_test core/tests/tool_host_test.cpp)
  target_link_libraries(tool_host_test PRIVATE pet_core)
  add_test(NAME tool_host_test COMMAND tool_host_test)

  add_executable(fmri_engine_test core/tests/fmri_engine_test.cpp)
  target_link_libraries(fmri_engine_test PRIVATE pet_core)
  add_test(NAME fmri_engine_test COMMAND fmri_engine_test)

  add_executable(dynpet_engine_test core/tests/dynpet_engine_test.cpp)
  target_link_libraries(dynpet_engine_test PRIVATE pet_core)
  add_test(NAME dynpet_engine_test COMMAND dynpet_engine_test)

  if(TARGET PkgConfig::DESKTOP)
    add_executable(dynpet_export_test native/tests/dynpet_export_test.cpp)
    target_include_directories(dynpet_export_test PRIVATE native/src linux/src)
    target_link_libraries(dynpet_export_test PRIVATE pet_core PkgConfig::DESKTOP)
    add_test(NAME dynpet_export_test COMMAND dynpet_export_test)
  elseif(WIN32)
    add_executable(dynpet_export_test native/tests/dynpet_export_test.cpp)
    target_include_directories(dynpet_export_test PRIVATE native/src)
    target_compile_definitions(dynpet_export_test PRIVATE UNICODE _UNICODE)
    target_link_libraries(dynpet_export_test PRIVATE pet_core gdi32 user32)
    add_test(NAME dynpet_export_test COMMAND dynpet_export_test)
  endif()
  if(TARGET PkgConfig::DESKTOP)
    add_executable(mrs_view_load_test native/tests/mrs_view_load_test.cpp)
    target_include_directories(mrs_view_load_test PRIVATE native/src linux/src)
    target_link_libraries(mrs_view_load_test PRIVATE pet_core PkgConfig::DESKTOP)
    add_test(NAME mrs_view_load_test COMMAND mrs_view_load_test)
  elseif(WIN32)
    add_executable(mrs_view_load_test native/tests/mrs_view_load_test.cpp)
    target_include_directories(mrs_view_load_test PRIVATE native/src)
    target_compile_definitions(mrs_view_load_test PRIVATE UNICODE _UNICODE)
    target_link_libraries(mrs_view_load_test PRIVATE pet_core gdi32 user32)
    add_test(NAME mrs_view_load_test COMMAND mrs_view_load_test)
  endif()

  add_executable(module_result_bundle_test core/tests/module_result_bundle_test.cpp)
  target_link_libraries(module_result_bundle_test PRIVATE pet_core)
  add_test(NAME module_result_bundle_test COMMAND module_result_bundle_test)

  add_executable(module_gpu_deps_test core/tests/module_gpu_deps_test.cpp)
  target_link_libraries(module_gpu_deps_test PRIVATE pet_core)
  add_test(NAME module_gpu_deps_test COMMAND module_gpu_deps_test)

  add_executable(module_pyenv_test core/tests/module_pyenv_test.cpp)
  target_link_libraries(module_pyenv_test PRIVATE pet_core)
  add_test(NAME module_pyenv_test COMMAND module_pyenv_test)

  add_executable(module_external_test core/tests/module_external_test.cpp)
  target_link_libraries(module_external_test PRIVATE pet_core)
  add_test(NAME module_external_test COMMAND module_external_test)

  add_executable(colour_map_test core/tests/colour_map_test.cpp)
  target_link_libraries(colour_map_test PRIVATE pet_core)
  add_test(NAME colour_map_test COMMAND colour_map_test)

  add_executable(pet_quant_test core/tests/pet_quant_test.cpp)
  target_link_libraries(pet_quant_test PRIVATE pet_core)
  add_test(NAME pet_quant_test COMMAND pet_quant_test)

  add_executable(image_png_test core/tests/image_png_test.cpp)
  target_link_libraries(image_png_test PRIVATE pet_core)
  add_test(NAME image_png_test COMMAND image_png_test)

  add_executable(nifti_test core/tests/nifti_test.cpp)
  target_link_libraries(nifti_test PRIVATE pet_core)
  add_test(NAME nifti_test COMMAND nifti_test)

  add_executable(overlay_raster_test core/tests/overlay_raster_test.cpp)
  target_link_libraries(overlay_raster_test PRIVATE pet_core)
  add_test(NAME overlay_raster_test COMMAND overlay_raster_test)

  add_executable(mask_edit_test core/tests/mask_edit_test.cpp)
  target_link_libraries(mask_edit_test PRIVATE pet_core)
  add_test(NAME mask_edit_test COMMAND mask_edit_test)

  add_executable(volume_projection_test core/tests/volume_projection_test.cpp)
  target_link_libraries(volume_projection_test PRIVATE pet_core)
  add_test(NAME volume_projection_test COMMAND volume_projection_test)

  add_executable(view3d_orientation_test core/tests/view3d_orientation_test.cpp)
  target_link_libraries(view3d_orientation_test PRIVATE pet_core)
  add_test(NAME view3d_orientation_test COMMAND view3d_orientation_test)

  add_executable(update_check_test core/tests/update_check_test.cpp)
  target_link_libraries(update_check_test PRIVATE pet_core)
  add_test(NAME update_check_test COMMAND update_check_test)

  add_executable(zip_test core/tests/zip_test.cpp)
  target_link_libraries(zip_test PRIVATE pet_core)
  add_test(NAME zip_test COMMAND zip_test)

  if(TARGET pet-viewer-linux)
    add_test(NAME linux_selftest COMMAND pet-viewer-linux
      ${CMAKE_CURRENT_SOURCE_DIR}/core/tests/fixtures/compressed_jpegls
      --selftest ${CMAKE_CURRENT_BINARY_DIR}/selftest)
  endif()

  # Проверка compute-шейдера трассировки на WARP: он есть на любом
  # windows-latest, поэтому GPU-код проверяется без видеокарты.
  if(WIN32)
    add_executable(trace_shader_test native/tests/trace_shader_test.cpp)
    target_include_directories(trace_shader_test PRIVATE native/src)
    target_link_libraries(trace_shader_test PRIVATE pet_core d3d11 d3dcompiler)
    add_test(NAME trace_shader_test COMMAND trace_shader_test)
  endif()

  add_executable(fusion_test core/tests/fusion_test.cpp)
  target_link_libraries(fusion_test PRIVATE pet_core)
  add_test(NAME fusion_test COMMAND fusion_test)

  add_executable(coreg_accuracy_test core/tests/coreg_accuracy_test.cpp)
  target_link_libraries(coreg_accuracy_test PRIVATE pet_core)
  add_test(NAME coreg_accuracy_test COMMAND coreg_accuracy_test)

  add_executable(multi_window_sync_test core/tests/multi_window_sync_test.cpp)
  target_link_libraries(multi_window_sync_test PRIVATE pet_core)
  target_compile_definitions(multi_window_sync_test PRIVATE
    FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/core/tests/fixtures")
  add_test(NAME multi_window_sync_test COMMAND multi_window_sync_test)

  add_executable(codec_test core/tests/codec_test.cpp)
  target_link_libraries(codec_test PRIVATE pet_core)
  add_test(NAME codec_test COMMAND codec_test ${CMAKE_CURRENT_SOURCE_DIR}/core/tests/fixtures)

  # Целые серии в каждом сжатом синтаксисе: проверяется и разбор
  # инкапсулированных пикселей, и совпадение с несжатым эталоном.
  add_executable(series_formats_test core/tests/series_formats_test.cpp)
  target_link_libraries(series_formats_test PRIVATE pet_core)
  target_compile_definitions(series_formats_test PRIVATE
    FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/core/tests/fixtures")
  add_test(NAME series_formats_test COMMAND series_formats_test)

  # Утилиты ручной проверки: контрольные числа по серии и дамп среза.
  add_executable(pacs_cli tools/pacs_cli.cpp)
  target_link_libraries(pacs_cli PRIVATE pet_core)
  add_executable(series_check tools/series_check.cpp)
  target_link_libraries(series_check PRIVATE pet_core)
  add_executable(slice_dump tools/slice_dump.cpp)
  target_link_libraries(slice_dump PRIVATE pet_core)
endif()
