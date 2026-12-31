// Общий PET/CT-вьюер: Win32 + Direct3D 11 или GTK + OpenGL.
//
// Что умеет: открыть папку или файл серии (аргумент командной строки,
// перетаскивание в окно, клавиша O), листать стек колесом, менять окно/уровень.
// Текстура среза — R32_FLOAT, поэтому HU уходят на GPU без потерь и без
// пересчёта в 16-битную шкалу.

#ifdef _WIN32
// NOMINMAX обязателен: windows.h иначе определяет макросы min/max,
// которые ломают std::min и std::max в MSVC.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

#include <d3d11.h>
#include <dxgi.h>
#else
#include "platform.hpp"
#include "drawing.hpp"
#include "dialogs.hpp"
#include "window.hpp"
#endif

#include "i18n_hooks.hpp"

#include <atomic>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dicom_series.hpp"
#include "colour_map.hpp"
#include "slice_report.hpp"
#include "volume_projection.hpp"
#include "pet/vr_render.hpp"
#include "pet/mr_skull_strip.hpp"
#include "pet/ct_sculpt.hpp"
#include "volume_grid.hpp"
#include "fusion.hpp"
#include "measurements.hpp"
#include "annotations.hpp"
#include "pet_quant.hpp"
#include "image_png.hpp"
#include "synthetic_volume.hpp"
#include "voi_mask.hpp"
#include "zip_extract.hpp"
#include "panel_icons.hpp"
#include "ui_tokens.hpp"
#include "dicom_net.hpp"
#include "dicom_export.hpp"
#include "tool_host.hpp"
#include "nifti.hpp"
#include "view_navigation.hpp"
#include "trace_camera.hpp"
#include "trace_shader.hpp"
#ifdef _WIN32
inline std::filesystem::path nativePath(std::wstring_view path) { return std::filesystem::path(path); }
inline std::wstring widePath(const std::filesystem::path& path) { return path.wstring(); }
#endif

// --- t74: временные папки ---------------------------------------------------
// Выгрузки ПАКС (pet-viewer-pacs-*) и распакованные ZIP (pet-viewer-archive-*)
// раньше жили в %TEMP% вечно. Теперь папки этого запуска удаляются при выходе,
// а остатки прошлых запусков подчищаются при старте.
std::mutex g_tempCleanupMutex;
std::vector<std::wstring> g_tempCleanupFolders;

void registerTempFolderForCleanup(const std::wstring& folder) {
  if (folder.empty()) return;
  std::lock_guard<std::mutex> lock(g_tempCleanupMutex);
  if (std::find(g_tempCleanupFolders.begin(), g_tempCleanupFolders.end(), folder) ==
      g_tempCleanupFolders.end()) {
    g_tempCleanupFolders.push_back(folder);
  }
}

void cleanupRegisteredTempFolders() {
  std::lock_guard<std::mutex> lock(g_tempCleanupMutex);
  for (const std::wstring& folder : g_tempCleanupFolders) {
    std::error_code ec;
    std::filesystem::remove_all(nativePath(folder), ec);
  }
  g_tempCleanupFolders.clear();
}

// Остатки прошлых запусков: папки pet-viewer-pacs-* / pet-viewer-archive-*
// старше 2 часов (свежие могут принадлежать другому открытому экземпляру).
void cleanupStaleTempFolders() {
  wchar_t temp[MAX_PATH] = {0};
  GetTempPathW(MAX_PATH, temp);
  if (!temp[0]) return;
  std::error_code ec;
  const auto cutoff = std::filesystem::file_time_type::clock::now() - std::chrono::hours(2);
  for (std::filesystem::directory_iterator it(nativePath(temp), ec), end;
       !ec && it != end; it.increment(ec)) {
    const std::filesystem::directory_entry& entry = *it;
    std::error_code ec2;
    if (!entry.is_directory(ec2) || ec2) continue;
    const std::wstring name = widePath(entry.path().filename());
    if (name.rfind(L"pet-viewer-pacs-", 0) != 0 && name.rfind(L"pet-viewer-archive-", 0) != 0) {
      continue;
    }
    std::error_code ec3;
    const auto ftime = entry.last_write_time(ec3);
    if (ec3 || ftime > cutoff) continue;
    std::filesystem::remove_all(entry.path(), ec3);
  }
}

// Активная серия NIfTI и её 4D-кадр. Как и остальные поля g_state, меняются
// местами со слотом PaneSeries при переключении панели: иначе NIfTI-объём
// одной панели «прилипал» к DICOM в соседней (сплюснутая картинка/чужой объём).
pet::NiftiVolume g_niftiSource;
std::string g_niftiSourcePath;
int g_niftiFrame = 0;


// Протокол измерений и снимок кадра. Определён ниже: ему нужны
// renderFrameToImage и widen, поэтому объявление глобальное — иначе вызов из
// анонимного namespace видел бы другую функцию и компилятор ругался бы на
// неоднозначность.
bool saveProtocol(const std::wstring& folder, std::wstring& savedPath, std::string& error);
void softRefreshStreamSeries(pet::DicomSeries series);
void applyPacsStreamResult(LPARAM payload);
// Фоновая корегистрация: сообщения окну о прогрессе и готовности.
constexpr UINT kMsgCoregProgress = WM_APP + 212;
constexpr UINT kMsgCoregDone = WM_APP + 213;

// Фоновая корегистрация: загрузка объёмов идёт в UI-потоке (строка
// прогресса «загрузка объёмов»), перебор параметров и ресемпл — в отдельном
// потоке; окно остаётся живым и показывает процент.
struct CoregJob {
  std::atomic<bool> running{false};
  std::atomic<int> percent{0};
  std::mutex mutex;
  std::string stage;
  bool ok = false;
  std::string message;
  pet::FusionParams params;
  pet::CoregReport report{};
  bool alignedReady = false;
  bool wantAligned = false;
  bool useNcc = false;
  int fixedRecord = -1;
  int movingRecord = -1;
  bool movingIsPet = false;
  pet::DicomSeries fixedSeries;
  pet::DicomSeries movingSeries;
  ULONGLONG lastPost = 0;
};
CoregJob g_coregJob;


std::uint64_t g_frameEpoch = 0;   // меняется при открытии серии/фьюжна
constexpr int kPacsPanelWidth = 256;
constexpr int kPacsRowHeight = 30;
struct PacsPanel {
  bool visible = false;
  std::vector<pet::PacsNode> nodes;
  int selected = 0;
  int target = -1;
  RECT bounds{0, 0, 0, 0};
  RECT rows[8]{};
  RECT echoRect{0, 0, 0, 0};
  RECT sendRect{0, 0, 0, 0};
  RECT addRect{0, 0, 0, 0};
  RECT editRect{0, 0, 0, 0};
  RECT closeRect{0, 0, 0, 0};
  // Редактор узла: как в RadiAnt, поля правятся прямо в панели.
  bool editing = false;
  int editIndex = -1;              // -1 — новый узел
  int editField = 0;               // 0 AE узла, 1 хост, 2 порт, 3 свой AE
  std::wstring editValues[4];
  RECT fieldRects[4]{};
  RECT saveRect{0, 0, 0, 0};
  RECT cancelRect{0, 0, 0, 0};
  RECT deleteRect{0, 0, 0, 0};
  // Свой (calling) AE title: с ним вьюер представляется ПАКС-серверу.
  std::wstring localAe = L"PETVIEWER";
};
extern PacsPanel g_pacsPanel;
void togglePacsPanel();
namespace pacs_dialog {
void open(HWND parent);
}

constexpr int kToolsPanelWidth = 256;
constexpr int kToolsRowHeight = 38;
constexpr int kToolsParamRowHeight = 22;
struct ToolsPanel {
  bool visible = false;
  std::vector<pet::ToolManifest> tools;
  int selected = 0;
  int hover = -1;
  int tipX = -1, tipY = -1;  // позиция мыши для подсказки полного значения параметра
  int listOffset = 0;
  // Параметры выбранного инструмента: подпись + поле значения.
  // paramRows — только ВИДИМЫЕ строки; paramScroll — смещение по полному списку.
  static constexpr int kMaxVisibleParams = 24;
  RECT paramsHeader{0, 0, 0, 0};
  RECT paramsViewport{0, 0, 0, 0};
  RECT paramRows[kMaxVisibleParams]{};
  RECT paramScrollBar{0, 0, 0, 0};
  RECT paramScrollThumb{0, 0, 0, 0};
  int visibleParams = 0;   // сколько строк сейчас на экране
  int paramTotal = 0;      // всего параметров у выбранного модуля
  int paramScroll = 0;     // индекс первого видимого параметра
  int selectedParam = 0;
  bool draggingParamScroll = false;
  int paramScrollDragY = 0;
  int paramScrollDragStart = 0;
  // Входы модуля (роли серий): клик листает подходящие серии из панели.
  RECT inputsHeader{0, 0, 0, 0};
  RECT inputRows[6]{};
  int visibleInputs = 0;
  std::vector<int> inputSeries;  // индекс в g_seriesPanel.records, -1 = нет
  std::vector<std::vector<int>> inputSeriesMulti;  // для ролей с multi=true (несколько серий)
  int expandedMultiInput = -1;                     // индекс раскрытого списка чекбоксов (-1 = свёрнут)
  struct MultiCheckHit {
    RECT rect{0, 0, 0, 0};
    int inputIndex = -1;
    int seriesIndex = -1;
  };
  std::vector<MultiCheckHit> multiCheckHits;
  // Таблица «серия → парадигма» (модули с paradigm_options, например фМРТ).
  struct ParadigmRowState {
    std::string uid;
    bool checked = true;
    std::string paradigm = "auto";
    bool userSet = false;
    bool autoT1 = false;  // строка была снята автоматически, потому что серия выбрана как T1
  };
  std::vector<ParadigmRowState> paradigmRows;  // по uid серии
  int paradigmScroll = 0;
  RECT paradigmViewport{0, 0, 0, 0};
  RECT paradigmScrollBar{0, 0, 0, 0};
  RECT paradigmScrollThumb{0, 0, 0, 0};
  int paradigmTotal = 0;
  int paradigmShown = 0;
  bool draggingParadigmScroll = false;
  int paradigmScrollDragY = 0;
  int paradigmScrollDragStart = 0;
  struct ParadigmHit {
    RECT row{0, 0, 0, 0};
    RECT check{0, 0, 0, 0};
    RECT paradigm{0, 0, 0, 0};
    int inputIndex = -1;
    int seriesIndex = -1;
  };
  std::vector<ParadigmHit> paradigmHits;
  RECT bounds{0, 0, 0, 0};
  RECT rows[8]{};
  int visibleRows = 8;
  RECT runRect{0, 0, 0, 0};
  RECT cancelRect{0, 0, 0, 0};
  RECT installRect{0, 0, 0, 0};
  RECT mrsRect{0, 0, 0, 0};  // «Установить MR Spectroscopy с GitHub», пока модуль не установлен
  RECT modulesDirRect{0, 0, 0, 0};     // иконка «Выбрать папку модулей…»
  bool modulesDirHover = false;
  RECT openResultRect{0, 0, 0, 0};     // иконка «Открыть сохранённый результат модуля…»
  bool openResultHover = false;
  RECT installFolderRect{0, 0, 0, 0};  // иконка «Установить внешний модуль из папки…»
  bool installFolderHover = false;
  RECT installZipRect{0, 0, 0, 0};     // иконка «Установить внешний модуль из архива (.zip)…»
  bool installZipHover = false;
  RECT uninstallRect{0, 0, 0, 0};      // иконка «Удалить установленный модуль»
  bool uninstallHover = false;
  bool installHover = false;           // нижняя кнопка «Установить модуль…»
  // Зажатая кнопка панели «Модули» (отклик на нажатие): 0 — нет,
  // 1 — папка, 2 — ZIP, 3 — удалить, 4 — результат, 5 — папка модулей,
  // 6 — закрыть, 7 — «Установить модуль…», 8 — «Запустить», 9 — «Отмена».
  int chromePress = 0;
  RECT progressRect{0, 0, 0, 0};
  RECT curveRect{0, 0, 0, 0};
  RECT closeRect{0, 0, 0, 0};
};
extern ToolsPanel g_toolsPanel;
void toggleToolsPanel();
bool toolsPanelParamScrollDrag(int mouseY);

namespace mpr3d { void setInvert(bool on); bool invert(); bool open(HWND parent); void refreshFusionAppearance(); bool exportPlanesRgb(std::vector<std::uint8_t>& rgb, int& width, int& height, std::string& info); }

bool pathLooksLikeNiftiW(const std::wstring& path);
bool openNiftiAsSeries(const std::wstring& pathW, bool quiet);
bool setNiftiFrame(int frame);
bool niftiStepFrame(int delta);
int niftiFrameCount();
int niftiCurrentFrame();
bool niftiFillTacAtMm(const double mm[3], std::vector<std::pair<double, double>>& curve);

inline int moduleReportPanelRightInset(int width);
inline void syncModuleSideBySideView();
inline bool isModuleResultTabId(const std::wstring& id);
inline void removeModuleResultTabState(const std::wstring& id);

void showAboutDialog(HWND parent);
// Тихая проверка обновлений (определена в about_dialog.hpp ниже).
constexpr UINT kMsgUpdateCheckDone = WM_APP + 240;
bool updateAvailable();
void startUpdateCheck(HWND window, bool again = false);
void onUpdateCheckDone(HWND window);

namespace {

void applyCoregistrationOutcome();

#ifdef _WIN32
const D3D_FEATURE_LEVEL kFeatureLevels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                            D3D_FEATURE_LEVEL_10_0};
constexpr UINT kFeatureLevelCount = 3;

const char* kShaderSource = R"(
cbuffer Params : register(b0)
{
    float width;
    float level;
    float scaleX;
    float scaleY;
    uint colourMap;     // 0 — серая, 1 — hot iron, 2 — радужная
    uint padding0;
    float panX;         // сдвиг картинки в долях окна
    float panY;
    uint invertDisplay; // F11 «Негатив»: инверсия яркости на экране
    uint rotQuarter;    // 0, 1 (90° CW), 2 (180°), 3 (90° CCW)
    uint flipH;         // отражение по горизонтали
    uint flipV;         // отражение по вертикали
};

Texture2D<float> sliceTexture : register(t0);
Texture2D<float4> colourTexture : register(t1);
SamplerState sliceSampler : register(s0);

struct VSOut
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
};

VSOut VSMain(uint vertexId : SV_VertexID)
{
    VSOut output;
    // Треугольник всегда покрывает весь экран. Пропорции среза задаются не
    // геометрией (иначе виден гипотенузный срез картинки по диагонали), а
    // координатами выборки в пиксельном шейдере.
    float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    output.uv = uv;
    output.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return output;
}

// Координата в изображении по координате на экране: 0..1 внутри среза,
// за пределами — поля (letterbox).
float2 imageUv(float2 screenUv)
{
    return (screenUv - 0.5 - float2(panX, panY)) / float2(scaleX, scaleY) + 0.5;
}

float2 transformUv(float2 p)
{
    if (flipH != 0) p.x = 1.0 - p.x;
    if (flipV != 0) p.y = 1.0 - p.y;
    uint r = rotQuarter & 3;
    if (r == 1) p = float2(p.y, 1.0 - p.x);
    else if (r == 2) p = float2(1.0 - p.x, 1.0 - p.y);
    else if (r == 3) p = float2(1.0 - p.y, p.x);
    return p;
}

bool outsideImage(float2 p)
{
    return p.x < 0.0 || p.x > 1.0 || p.y < 0.0 || p.y > 1.0;
}

float4 letterboxColour()
{
    // Тот же фон, что и у окна: поля не должны спорить с панелью.
    return float4(0.0, 0.0, 0.0, 1.0);
}

// Те же остановки, что в core/src/colour_map.cpp.
float3 mapColour(float value)
{
    float v = saturate(value);
    if (colourMap == 1)
    {
        const float p[5] = {0.00, 0.25, 0.50, 0.75, 1.00};
        const float3 c[5] = {float3(0.00, 0.00, 0.00), float3(0.43, 0.00, 0.00),
                             float3(0.78, 0.24, 0.00), float3(1.00, 0.71, 0.12),
                             float3(1.00, 1.00, 1.00)};
        for (uint i = 0; i < 4; ++i)
        {
            if (v <= p[i + 1] || i == 3)
            {
                float t = saturate((v - p[i]) / max(p[i + 1] - p[i], 0.001));
                return lerp(c[i], c[i + 1], t);
            }
        }
    }
    else if (colourMap == 2)
    {
        const float p[5] = {0.00, 0.25, 0.50, 0.75, 1.00};
        const float3 c[5] = {float3(0.00, 0.00, 0.51), float3(0.00, 0.47, 1.00),
                             float3(0.00, 0.86, 0.35), float3(1.00, 0.86, 0.00),
                             float3(1.00, 0.16, 0.00)};
        for (uint i = 0; i < 4; ++i)
        {
            if (v <= p[i + 1] || i == 3)
            {
                float t = saturate((v - p[i]) / max(p[i + 1] - p[i], 0.001));
                return lerp(c[i], c[i + 1], t);
            }
        }
    }
    return float3(v, v, v);
}

float4 PSMain(VSOut input) : SV_Target
{
    float2 p = imageUv(input.uv);
    if (outsideImage(p)) return letterboxColour();
    p = transformUv(p);
    float hu = sliceTexture.Sample(sliceSampler, p);
    float lower = level - width * 0.5;
    float value = saturate((hu - lower) / max(width, 1.0));
    // t76u / T-14: раньше PSMain всегда отдавал серое, а mapColour жил только
    // в PSTrace. Из-за этого MPR (mprView + PSMain) оставался серым даже при
    // выбранной Hot Iron / Rainbow — в стеке цвет шёл через uploadMappedSlice,
    // а в MPR карта молча игнорировалась. Теперь та же карта, что у MIP.
    float3 rgb = (colourMap != 0) ? mapColour(value) : float3(value, value, value);
    if (invertDisplay != 0) rgb = 1.0 - rgb;
    return float4(rgb, 1.0);
}

// Цветной срез (RGB): окно/уровень не применяется, цвет идёт как есть.
float4 PSColour(VSOut input) : SV_Target
{
    float2 p = imageUv(input.uv);
    if (outsideImage(p)) return letterboxColour();
    p = transformUv(p);
    float3 rgb = colourTexture.Sample(sliceSampler, p).rgb;
    if (invertDisplay != 0) rgb = 1.0 - rgb;
    return float4(rgb, 1.0);
}

// Проекции MIP/VR считаются compute-шейдером в одноканальную текстуру (t0):
// карта цветов применяется здесь.
float4 PSTrace(VSOut input) : SV_Target
{
    float2 p = imageUv(input.uv);
    if (outsideImage(p)) return letterboxColour();
    float3 rgb = mapColour(sliceTexture.Sample(sliceSampler, p));
    // Негатив для 3D MIP / ПЭТ-инверсии; VR (padding0 == 1) не инвертируем.
    if (invertDisplay != 0 && padding0 != 1) rgb = 1.0 - rgb;
    return float4(rgb, 1.0);
}
)";

const char* kMprShaderSource = R"(
cbuffer MprParams : register(b0)
{
    uint fixedAxis;     // ось объёма, по которой берётся срез
    uint uAxis;         // ось объёма, идущая по горизонтали
    uint vAxis;         // ось объёма, идущая по вертикали
    uint uFlip;         // 1 — горизонталь перевёрнута
    uint vFlip;         // 1 — вертикаль перевёрнута
    uint sliceIndex;
    uint outWidth;
    uint outHeight;
    uint volumeWidth;
    uint volumeHeight;
    uint volumeDepth;
    uint padding;
};

Texture3D<float> volume : register(t0);
SamplerState linearSampler : register(s0);
RWTexture2D<float> output : register(u0);

[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= outWidth || id.y >= outHeight) return;

    // Индекс воксела собирается из трёх осей: какая фиксирована, а какие
    // образуют плоскость, решает процессор по ориентации серии. Запись в
    // компоненту вектора по динамическому индексу HLSL не разрешает, поэтому
    // каждая компонента выбирается статически.
    uint uCoord = uFlip != 0 ? (outWidth - 1 - id.x) : id.x;
    uint vCoord = vFlip != 0 ? (outHeight - 1 - id.y) : id.y;
    uint3 index = uint3(
        fixedAxis == 0 ? sliceIndex : (uAxis == 0 ? uCoord : vCoord),
        fixedAxis == 1 ? sliceIndex : (uAxis == 1 ? uCoord : vCoord),
        fixedAxis == 2 ? sliceIndex : (uAxis == 2 ? uCoord : vCoord));

    float3 uv = (float3(index) + 0.5) / float3(volumeWidth, volumeHeight, volumeDepth);
    output[id.xy] = volume.SampleLevel(linearSampler, uv, 0);
}
)";

// Панель инструментов: GDI рисует её в DIB, кадр загружается в текстуру, а
// этот шейдер выводит её полосой сверху. Высота полосы задаётся viewport'ом,
// поэтому текст остаётся системным шрифтом и не мылится.
const char* kPanelShaderSource = R"(
struct VSOut
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
};

VSOut VSPanel(uint vertexId : SV_VertexID)
{
    VSOut output;
    float2 uv = float2((vertexId << 1) & 2, vertexId & 2);
    output.uv = uv;
    // Вершина 0 — левый верхний угол: uv (0,0) совпадает с первой строкой DIB.
    output.position = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return output;
}

Texture2D<float4> panelTexture : register(t0);
SamplerState panelSampler : register(s0);

float4 PSPanel(VSOut input) : SV_Target
{
    return float4(panelTexture.Sample(panelSampler, input.uv).rgb, 1.0);
}

// Поверхностный слой измерений: GDI не умеет альфу в DIB, поэтому
// прозрачность задаётся ключевым цветом (маджента), а остальные пиксели
// рисуются поверх кадра.
float4 PSOverlay(VSOut input) : SV_Target
{
    float4 c = panelTexture.Sample(panelSampler, input.uv);
    // Ключ прозрачности: маджента из GDI FillRect (пустые пиксели слоя).
    if (c.r > 0.98 && c.g < 0.02 && c.b > 0.98) discard;
    // Альфа из BGRA: карты/маски пишут её с учётом opacity. Legacy-пиксели
    // без альфы (GDI TextOut и т.п.) остаются непрозрачными (a=1).
    float a = (c.a > 0.004) ? c.a : 1.0;
    return float4(c.rgb, a);
}
)";

// Вывод MIP/VR. Текстура трассировки — RGBA32F: у VR там уже готовый цвет
// с освещением, у MIP — яркость в красном канале. Общий PSTrace из шейдера
// среза читает Texture2D<float> и от MIP/VR берёт только один канал, поэтому
// объём терял цвет и выглядел плоским.
const char* kTraceDisplayShader = R"(
cbuffer Params : register(b0)
{
    float width;
    float level;
    float scaleX;
    float scaleY;
    uint colourMap;
    uint showRgb;       // 1 — отдать RGB как есть (VR), 0 — раскрасить скаляр (MIP)
    float panX;
    float panY;
};

Texture2D<float4> traceTexture : register(t0);
SamplerState traceSampler : register(s0);

struct VSOut
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
};

float2 imageUv(float2 screenUv)
{
    return (screenUv - 0.5 - float2(panX, panY)) / float2(scaleX, scaleY) + 0.5;
}

bool outsideImage(float2 p)
{
    return p.x < 0.0 || p.x > 1.0 || p.y < 0.0 || p.y > 1.0;
}

float4 letterboxColour()
{
    return float4(0.0, 0.0, 0.0, 1.0);
}

float3 mapColour(float value)
{
    float v = saturate(value);
    if (colourMap == 1)
    {
        const float p[5] = {0.00, 0.25, 0.50, 0.75, 1.00};
        const float3 c[5] = {float3(0.00, 0.00, 0.00), float3(0.43, 0.00, 0.00),
                             float3(0.78, 0.24, 0.00), float3(1.00, 0.71, 0.12),
                             float3(1.00, 1.00, 1.00)};
        for (uint i = 0; i < 4; ++i)
        {
            if (v <= p[i + 1] || i == 3)
            {
                float t = saturate((v - p[i]) / max(p[i + 1] - p[i], 0.001));
                return lerp(c[i], c[i + 1], t);
            }
        }
    }
    else if (colourMap == 2)
    {
        const float p[5] = {0.00, 0.25, 0.50, 0.75, 1.00};
        const float3 c[5] = {float3(0.00, 0.00, 0.51), float3(0.00, 0.47, 1.00),
                             float3(0.00, 0.86, 0.35), float3(1.00, 0.86, 0.00),
                             float3(1.00, 0.16, 0.00)};
        for (uint i = 0; i < 4; ++i)
        {
            if (v <= p[i + 1] || i == 3)
            {
                float t = saturate((v - p[i]) / max(p[i + 1] - p[i], 0.001));
                return lerp(c[i], c[i + 1], t);
            }
        }
    }
    return float3(v, v, v);
}

float4 PSTrace(VSOut input) : SV_Target
{
    float2 p = imageUv(input.uv);
    if (outsideImage(p)) return showRgb == 2 ? float4(1.0, 1.0, 1.0, 1.0) : letterboxColour();
    float4 texel = traceTexture.Sample(traceSampler, p);
    if (showRgb != 0) return float4(saturate(texel.rgb), 1.0);
    return float4(mapColour(texel.r), 1.0);
}
)";

using D3DCompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
                                      LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
#else
#include "renderer.hpp"
#endif

// Кэш декодированных срезов: листание назад-вперёд не должно читать диск.
struct SliceCache {
  std::size_t budget = 768ull * 1024 * 1024;
  std::size_t used = 0;
  std::unordered_map<int, std::vector<std::int16_t>> pixels;
  std::unordered_map<int, std::list<int>::iterator> positions;
  std::list<int> order;

  const std::vector<std::int16_t>* get(int index) {
    auto found = pixels.find(index);
    if (found == pixels.end()) return nullptr;
    order.erase(positions[index]);
    order.push_front(index);
    positions[index] = order.begin();
    return &found->second;
  }

  void put(int index, std::vector<std::int16_t> data) {
    if (pixels.count(index) != 0) return;
    used += data.size() * sizeof(std::int16_t);
    order.push_front(index);
    positions[index] = order.begin();
    pixels.emplace(index, std::move(data));
    while (used > budget && order.size() > 4) {
      const int victim = order.back();
      order.pop_back();
      auto entry = pixels.find(victim);
      if (entry != pixels.end()) {
        used -= entry->second.size() * sizeof(std::int16_t);
        pixels.erase(entry);
      }
      positions.erase(victim);
    }
  }

  void clear() {
    pixels.clear();
    positions.clear();
    order.clear();
    used = 0;
  }
};

enum SuvDisplay { kSuvRaw = 0, kSuvBw = 1, kSuvLbm = 2 };

struct AppState
#ifndef _WIN32
    : glrender::State
#endif
{
  HWND window = nullptr;
#ifdef _WIN32
  ID3D11Device* device = nullptr;
  ID3D11DeviceContext* context = nullptr;
  IDXGISwapChain* swapChain = nullptr;
  ID3D11RenderTargetView* renderTarget = nullptr;
  ID3D11VertexShader* vertexShader = nullptr;
  ID3D11PixelShader* pixelShader = nullptr;
  ID3D11Buffer* constantBuffer = nullptr;
  ID3D11Texture2D* sliceTexture = nullptr;
  ID3D11ShaderResourceView* sliceView = nullptr;
  // Цветной срез: отдельная текстура RGBA8 и свой пиксельный шейдер.
  ID3D11PixelShader* colourShader = nullptr;
  ID3D11Texture2D* colourTexture = nullptr;
  ID3D11ShaderResourceView* colourView = nullptr;
#endif
  int colourWidth = 0;
  int colourHeight = 0;
  bool sliceIsColour = false;
#ifdef _WIN32
  ID3D11SamplerState* sampler = nullptr;
  ID3D11RasterizerState* rasterizer = nullptr;
  // MPR: объём в 3D-текстуре и compute-шейдер, который режет его плоскостью.
  ID3D11ComputeShader* mprShader = nullptr;
  ID3D11Buffer* mprParams = nullptr;
  ID3D11Texture3D* volumeTexture = nullptr;
  ID3D11ShaderResourceView* volumeView = nullptr;
  ID3D11Texture3D* cutMaskTexture = nullptr;
  ID3D11ShaderResourceView* cutMaskView = nullptr;
  ID3D11Texture2D* mprTexture = nullptr;
  ID3D11ShaderResourceView* mprView = nullptr;
  ID3D11UnorderedAccessView* mprUav = nullptr;
#endif
  int volumeWidth = 0;
  int volumeHeight = 0;
  int volumeDepth = 0;
  int viewMode = 0;    // 0 — стек срезов, 1/2/3 — аксиальная/корональная/сагиттальная
  // Плоскость только выбрана: объём ещё не построен, поэтому номер среза
  // ставится по центру уже после его создания.
  bool mprCenterPending = true;
  // 3D-проекция максимальной интенсивности: MIP считается на процессоре
  // (ядро pet::renderMip, оно же проверено тестами на Linux), но результат
  // отдаётся той же текстуре, что и срез.
  bool mipMode = false;
  double mipYaw = 25.0;
  double mipPitch = 15.0;
  double mipZoom = 1.0;          // 1 — объём целиком в кадре
  double vrOpacity = 0.85;
  double mipSlabMm = 12.0;       // толщина слоя MIP, мм
  double mipSlabOffsetMm = 0.0;  // положение центра слоя вдоль луча
  bool orbitDragging = false;    // левая кнопка в MIP/VR крутит камеру
  bool sliceWindowSaved = false;
  float savedWindowWidth = 400.0f;
  float savedWindowLevel = 40.0f;
  pet::ColourMap savedMap = pet::ColourMap::Gray;
  bool mapSaved = false;
  bool displayMip = false;         // на экране кадр MIP (окно уже применено)
  // Трассировка луча на compute-шейдере: и MIP, и объёмный рендер считает
  // видеокарта. Процессорные версии остаются запасным путём для машин без
  // поддержки compute-шейдеров.
#ifdef _WIN32
  ID3D11ComputeShader* traceShader = nullptr;
  ID3D11ComputeShader* cinematicShader = nullptr;
  ID3D11ComputeShader* cinematicDenoiseShader = nullptr;
  ID3D11Buffer* traceParams = nullptr;
  ID3D11Texture2D* traceTexture = nullptr;
  ID3D11ShaderResourceView* traceView = nullptr;
  ID3D11UnorderedAccessView* traceUav = nullptr;
  ID3D11Buffer* cinematicAccumBuffer = nullptr;
  ID3D11UnorderedAccessView* cinematicAccumUav = nullptr;
  ID3D11ComputeShader* lightVolumeShader = nullptr;
  ID3D11Texture3D* lightVolumeTexture = nullptr;
  ID3D11ShaderResourceView* lightVolumeView = nullptr;
  ID3D11UnorderedAccessView* lightVolumeUav = nullptr;
  int lightVolumeSize = 0;
#endif
  int traceWidth = 0;
  int traceHeight = 0;
  bool traceDisplay = false;
  std::string traceError;
  std::string cinematicError;
  // Фьюжн PET/CT: второй объём в координатах пациента.
  pet::DicomSeries fusionSeries;
  pet::VolumeGrid fusionVolume;
  bool fusionLoaded = false;
  bool fusionVisible = false;
  bool fusionDisplay = false;
  // Ч/б вычитание ПЭТ/ПЭТ (или основы и двигаемой) в этом окне.
  bool fusionSubtract = false;
  pet::FusionParams fusionParams;
  // Калибровка SUVbw по метаданным ПЭТ: вес, доза, время инъекции. Без неё
  // фьюжн и VOI показывают сырые значения, а не SUV.
  pet::SuvCalibration suv;     // SUVbw
  pet::SuvCalibration suvLbm;  // SUVlbm: другая масса, другой множитель
  // 0 — сырые значения, 1 — SUVbw, 2 — SUVlbm.
  int suvMode = kSuvBw;
  double suvPeak = 0.0;    // SUVpeak последнего VOI
  // Гистограмма значений последнего ROI/VOI (клавиша H). Хранится не в
  // состоянии вида, а сама по себе: график относится к измерению, а оно
  // привязано к панели и срезу, и после листания не переезжает.
  bool histogramVisible = false;
  // Сколько столбиков нарисовала панель в последний вызов. Нужен проверке:
  // читать пиксели с окна на раннере нельзя (скрытый сеанс), а счётчик
  // доказывает, что панель действительно что-то нарисовала.
  int histogramBarsDrawn = 0;
  std::vector<std::uint8_t> fusionRgb;
  pet::ColourMap map = pet::ColourMap::Gray;   // цветовая карта для серых срезов
  std::vector<std::int16_t> volumeVoxels;
  std::vector<std::int16_t> mipCache;   // кадр MIP в виде, который ждёт uploadSlice
  int mprIndex = 0;
  int mprWidth = 0;
  int mprHeight = 0;
  // Физический размер пикселя вида: по нему считаются пропорции, когда
  // шаг между срезами отличается от шага внутри среза.
  float viewPixelWidth = 1.0f;
  float viewPixelHeight = 1.0f;
  int sliceWidth = 0;
  int sliceHeight = 0;
  int sliceTexWidth = 0;
  int sliceTexHeight = 0;
  int sliceIndex = 0;
  int sliceCount = 0;
  float windowWidth = 400.0f;
  float windowLevel = 40.0f;
  int sliceMin = 0;
  int sliceMax = 0;
  bool windowAuto = false;
  bool sliceDirty = true;
  bool synthetic = true;   // демо-объём, пока не открыта настоящая серия
  // Объём целиком в volumeVoxels (NIfTI): sliceFor не ходит в DICOM-файлы.
  bool memoryVolume = false;
  bool mprDisplayFromSlice = false;  // NIfTI: MPR через uploadSlice, не mprView
  bool deviceReady = false;
  // Тихий режим: без MessageBox, чтобы автотест не завис на диалоге.
  bool quiet = false;
  // Перетаскивание мышью: правая кнопка — окно/уровень, левая — листание.
  bool windowDragging = false;
  bool sliceDragging = false;
  int dragX = 0;
  int dragY = 0;
  float dragWindowWidth = 400.0f;
  float dragWindowLevel = 40.0f;
  pet::DicomSeries series;
  SliceCache cache;
  std::wstring title;
  LARGE_INTEGER frequency{};
  LARGE_INTEGER lastCounter{};
  int framesSinceTitle = 0;
  double elapsedSinceTitle = 0.0;
  std::string error;
  std::string mprError;   // текст ошибки компиляции compute-шейдера
#ifdef _WIN32
  // Панель инструментов: GDI-рисунок в DIB, текстура и шейдер вывода.
  ID3D11VertexShader* panelVertexShader = nullptr;
  ID3D11PixelShader* panelShader = nullptr;
  // Раскраска проекций MIP/VR: они приходят одноканальными.
  ID3D11PixelShader* tracePixelShader = nullptr;
  ID3D11Texture2D* panelTexture = nullptr;
  ID3D11ShaderResourceView* panelView = nullptr;
#endif
  HDC panelDc = nullptr;
  HBITMAP panelBitmap = nullptr;
  HGDIOBJ panelOldBitmap = nullptr;
  void* panelBits = nullptr;
  HFONT panelFont = nullptr;
  int panelWidth = 0;
  int panelHeight = 0;
  int panelScale = 1;           // масштаб DIB панели (Linux HiDPI)
  int panelHover = -1;          // кнопка под курсором, -1 — нет
  int panelPress = -1;          // t77u: зажатая кнопка панели (sunken feedback)
  std::wstring panelSignature;  // что нарисовано: по нему решается перерисовка
#ifdef _WIN32
  // Слой измерений поверх всех окон: GDI-рисунок, текстура и шейдер.
  ID3D11PixelShader* overlayShader = nullptr;
  ID3D11BlendState* overlayBlendState = nullptr;
  ID3D11Texture2D* overlayTexture = nullptr;
  ID3D11ShaderResourceView* overlayView = nullptr;
#endif
  HDC overlayDc = nullptr;
  HBITMAP overlayBitmap = nullptr;
  HGDIOBJ overlayOldBitmap = nullptr;
  void* overlayBits = nullptr;
  int overlayWidth = 0;
  int overlayHeight = 0;
  int overlayScale = 1;         // масштаб DIB оверлея (Linux HiDPI)
  std::wstring overlaySignature;  // что нарисовано в слое измерений
  std::wstring sharedSignature;   // общие параметры всех панелей
  float panX = 0.0f;              // сдвиг картинки, доли панели
  float panY = 0.0f;
  float imageZoom = 1.0f;
  double cursor3dMm[3] = {0, 0, 0};
  bool cursor3dVisible = false;
  // Готовый кадр со всеми панелями. Текстуры срезов общие, поэтому при
  // нескольких окнах их нельзя просто перерисовать: кэш снимается сразу
  // после пересчёта и выводится в спокойных кадрах одним треугольником.
#ifdef _WIN32
  ID3D11Texture2D* frameTexture = nullptr;
  ID3D11ShaderResourceView* frameView = nullptr;
#endif
  int frameWidth = 0;
  int frameHeight = 0;
};

AppState g_state;
// Масштаб HiDPI на Linux (1 — обычный экран, 2 — HiDPI): DIB панели и
// оверлея и их GL-текстуры живут в физических пикселях width*scale.
int g_uiScale = 1;

// Калибровка, которой сейчас подписаны измерения: SUVbw, SUVlbm или сырые.
// В режиме сырых возвращается SUVbw — он нужен только для множителя 1.
const pet::SuvCalibration& displaySuv() {
  return g_state.suvMode == kSuvLbm ? g_state.suvLbm : g_state.suv;
}

// Показывать ли SUV вместо сырых значений прямо сейчас.
bool suvShown() {
  return g_state.suvMode != kSuvRaw && displaySuv().available;
}

// Показывает ли окно ПЭТ-данные (см. определение): шкала SUV и кнопки
// % / SUVbw / SUVlbm относятся только к таким окнам.
bool paneShowsPet(int pane);

#ifdef _WIN32
template <class T>
void releaseCom(T*& pointer) {
  if (pointer) {
    pointer->Release();
    pointer = nullptr;
  }
}
#endif

template <class Series>
void releaseVolumeTextures(Series& series) {
#ifdef _WIN32
  releaseCom(series.volumeView);
  releaseCom(series.volumeTexture);
#else
  if (series.volumeTexture && linuxMakeCurrent(g_state.window)) {
    glrender::releaseTexture(series.volumeTexture);
  }
#endif
}

bool graphicsReady() {
#ifdef _WIN32
  return g_state.deviceReady && g_state.context && g_state.swapChain && g_state.renderTarget;
#else
  return g_state.deviceReady && linuxMakeCurrent(g_state.window);
#endif
}

void stopSlicePrefetch();

void releaseAll() {
  stopSlicePrefetch();
#ifdef _WIN32
  auto release = [](auto*& pointer) {
    if (pointer) {
      pointer->Release();
      pointer = nullptr;
    }
  };
#endif
  if (g_state.panelOldBitmap && g_state.panelDc) {
    SelectObject(g_state.panelDc, g_state.panelOldBitmap);
    g_state.panelOldBitmap = nullptr;
  }
  if (g_state.panelBitmap) {
    DeleteObject(g_state.panelBitmap);
    g_state.panelBitmap = nullptr;
  }
  if (g_state.panelDc) {
    DeleteDC(g_state.panelDc);
    g_state.panelDc = nullptr;
  }
  g_state.panelBits = nullptr;
  if (g_state.panelFont) {
    DeleteObject(g_state.panelFont);
    g_state.panelFont = nullptr;
  }
#ifdef _WIN32
  release(g_state.panelView);
  release(g_state.panelTexture);
  releaseCom(g_state.frameView);
  releaseCom(g_state.frameTexture);
  release(g_state.overlayView);
  release(g_state.overlayTexture);
  release(g_state.overlayBlendState);
  release(g_state.overlayShader);
#endif
  if (g_state.overlayDc && g_state.overlayOldBitmap) {
    SelectObject(g_state.overlayDc, g_state.overlayOldBitmap);
    g_state.overlayOldBitmap = nullptr;
  }
  if (g_state.overlayBitmap) DeleteObject(g_state.overlayBitmap);
  if (g_state.overlayDc) DeleteDC(g_state.overlayDc);
  g_state.overlayBitmap = nullptr;
  g_state.overlayDc = nullptr;
  g_state.overlayBits = nullptr;
#ifdef _WIN32
  release(g_state.tracePixelShader);
  release(g_state.panelShader);
  release(g_state.panelVertexShader);
  release(g_state.cinematicAccumUav);
  release(g_state.cinematicAccumBuffer);
  release(g_state.traceUav);
  release(g_state.traceView);
  release(g_state.traceTexture);
  release(g_state.traceParams);
  release(g_state.lightVolumeUav);
  release(g_state.lightVolumeView);
  release(g_state.lightVolumeTexture);
  release(g_state.lightVolumeShader);
  g_state.lightVolumeSize = 0;
  release(g_state.cinematicDenoiseShader);
  release(g_state.cinematicShader);
  release(g_state.traceShader);
  release(g_state.mprUav);
  release(g_state.mprView);
  release(g_state.mprTexture);
  release(g_state.cutMaskView);
  release(g_state.cutMaskTexture);
  release(g_state.volumeView);
  release(g_state.volumeTexture);
  release(g_state.mprParams);
  release(g_state.mprShader);
  release(g_state.rasterizer);
  release(g_state.sampler);
  release(g_state.sliceView);
  release(g_state.sliceTexture);
  release(g_state.colourView);
  release(g_state.colourTexture);
  release(g_state.colourShader);
  release(g_state.constantBuffer);
  release(g_state.pixelShader);
  release(g_state.vertexShader);
  release(g_state.renderTarget);
  release(g_state.swapChain);
  release(g_state.context);
  release(g_state.device);
#else
  if (graphicsReady()) g_state.release();
  g_state.deviceReady = false;
#endif
}

std::wstring widen(const std::string& text) {
#ifndef _WIN32
  return linuxWide(text);
#else
  if (text.empty()) return {};
  const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
  if (size <= 1) return {};
  std::wstring wide(static_cast<std::size_t>(size), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), size);
  wide.resize(static_cast<std::size_t>(size - 1));
  return wide;
#endif
}

// Предупреждение. В тихом режиме диалог не показывается: автотест должен
// завершаться сам, а текст ошибки остаётся в отчёте.
void showWarning(HWND window, const std::string& text, const wchar_t* title) {
  g_state.error = text;
  if (g_state.quiet) return;
  // t71u: отсутствие ПЭТ для фьюжна — не повод для модального окна.
  if (text.find("no PET volume for fusion") != std::string::npos) return;
  MessageBoxW(window, widen(text).c_str(), title, MB_ICONWARNING);
}

std::string narrow(const std::wstring& text) {
#ifndef _WIN32
  return linuxUtf8(text);
#else
  if (text.empty()) return {};
  const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
  if (size <= 1) return {};
  std::string out(static_cast<std::size_t>(size), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out.data(), size, nullptr, nullptr);
  out.resize(static_cast<std::size_t>(size - 1));
  return out;
#endif
}

#ifdef _WIN32
bool compileShaders() {
  HMODULE compiler = LoadLibraryW(L"d3dcompiler_47.dll");
  if (!compiler) {
    g_state.error = "d3dcompiler_47.dll not found";
    return false;
  }
  auto compile = reinterpret_cast<D3DCompileFn>(
      reinterpret_cast<void*>(GetProcAddress(compiler, "D3DCompile")));
  if (!compile) {
    g_state.error = "D3DCompile entry point not found";
    return false;
  }

  ID3DBlob* vertexBlob = nullptr;
  ID3DBlob* pixelBlob = nullptr;
  ID3DBlob* errors = nullptr;

  HRESULT hr = compile(kShaderSource, std::strlen(kShaderSource), "shader.hlsl", nullptr, nullptr,
                       "VSMain", "vs_4_0", 0, 0, &vertexBlob, &errors);
  if (FAILED(hr)) {
    if (errors) {
      g_state.error = static_cast<const char*>(errors->GetBufferPointer());
      errors->Release();
    } else {
      g_state.error = "vertex shader compilation failed";
    }
    return false;
  }

  hr = compile(kShaderSource, std::strlen(kShaderSource), "shader.hlsl", nullptr, nullptr, "PSMain",
               "ps_4_0", 0, 0, &pixelBlob, &errors);
  if (FAILED(hr)) {
    if (errors) {
      g_state.error = static_cast<const char*>(errors->GetBufferPointer());
      errors->Release();
    } else {
      g_state.error = "pixel shader compilation failed";
    }
    vertexBlob->Release();
    return false;
  }

  hr = g_state.device->CreateVertexShader(vertexBlob->GetBufferPointer(), vertexBlob->GetBufferSize(),
                                          nullptr, &g_state.vertexShader);
  if (SUCCEEDED(hr)) {
    hr = g_state.device->CreatePixelShader(pixelBlob->GetBufferPointer(), pixelBlob->GetBufferSize(),
                                           nullptr, &g_state.pixelShader);
  }
  vertexBlob->Release();
  pixelBlob->Release();

  if (FAILED(hr)) {
    g_state.error = "shader object creation failed";
    return false;
  }

  // Панельный шейдер: если не собрался, окно останется без панели, но
  // изображение показывается.
  ID3DBlob* panelVertexBlob = nullptr;
  ID3DBlob* panelPixelBlob = nullptr;
  ID3DBlob* panelErrors = nullptr;
  hr = compile(kPanelShaderSource, std::strlen(kPanelShaderSource), "panel.hlsl", nullptr, nullptr,
               "VSPanel", "vs_4_0", 0, 0, &panelVertexBlob, &panelErrors);
  if (SUCCEEDED(hr)) {
    hr = compile(kPanelShaderSource, std::strlen(kPanelShaderSource), "panel.hlsl", nullptr,
                 nullptr, "PSPanel", "ps_4_0", 0, 0, &panelPixelBlob, &panelErrors);
  }
  if (SUCCEEDED(hr)) {
    hr = g_state.device->CreateVertexShader(panelVertexBlob->GetBufferPointer(),
                                            panelVertexBlob->GetBufferSize(), nullptr,
                                            &g_state.panelVertexShader);
  }
  if (SUCCEEDED(hr)) {
    hr = g_state.device->CreatePixelShader(panelPixelBlob->GetBufferPointer(),
                                           panelPixelBlob->GetBufferSize(), nullptr,
                                           &g_state.panelShader);
  }
  // Тот же вершинный шейдер, но с отсечением ключевого цвета.
  if (panelVertexBlob) {
    ID3DBlob* overlayBlob = nullptr;
    ID3DBlob* overlayErrors = nullptr;
    if (SUCCEEDED(compile(kPanelShaderSource, std::strlen(kPanelShaderSource), "panel.hlsl",
                          nullptr, nullptr, "PSOverlay", "ps_4_0", 0, 0, &overlayBlob,
                          &overlayErrors))) {
      g_state.device->CreatePixelShader(overlayBlob->GetBufferPointer(),
                                        overlayBlob->GetBufferSize(), nullptr,
                                        &g_state.overlayShader);
    }
    if (overlayBlob) overlayBlob->Release();
    if (overlayErrors) overlayErrors->Release();
  }
  {
    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    g_state.device->CreateBlendState(&bd, &g_state.overlayBlendState);
  }
  if (panelVertexBlob) panelVertexBlob->Release();
  if (panelPixelBlob) panelPixelBlob->Release();
  if (panelErrors) panelErrors->Release();

  // Шейдер цвета компилируем отдельно: если он не собрался, цветные серии
  // покажутся серыми, но вьюер продолжит работать.
  ID3DBlob* colourBlob = nullptr;
  ID3DBlob* colourErrors = nullptr;
  hr = compile(kShaderSource, std::strlen(kShaderSource), "shader.hlsl", nullptr, nullptr,
               "PSColour", "ps_4_0", 0, 0, &colourBlob, &colourErrors);
  ID3DBlob* tracePixelBlob = nullptr;
  ID3DBlob* tracePixelErrors = nullptr;
  if (SUCCEEDED(hr)) {
    hr = compile(kTraceDisplayShader, std::strlen(kTraceDisplayShader), "trace-display.hlsl",
                 nullptr, nullptr, "PSTrace", "ps_4_0", 0, 0, &tracePixelBlob, &tracePixelErrors);
  }
  if (SUCCEEDED(hr)) {
    hr = g_state.device->CreatePixelShader(tracePixelBlob->GetBufferPointer(),
                                           tracePixelBlob->GetBufferSize(), nullptr,
                                           &g_state.tracePixelShader);
  }
  if (tracePixelBlob) tracePixelBlob->Release();
  if (tracePixelErrors) tracePixelErrors->Release();
  hr = S_OK;
  if (SUCCEEDED(hr)) {
    hr = g_state.device->CreatePixelShader(colourBlob->GetBufferPointer(),
                                           colourBlob->GetBufferSize(), nullptr,
                                           &g_state.colourShader);
  }
  if (colourBlob) colourBlob->Release();
  if (colourErrors) colourErrors->Release();

  // Compute-шейдер для MPR. Если он не собрался (старый драйвер), вьюер
  // продолжает работать со стеком срезов, а не падает.
  ID3DBlob* mprBlob = nullptr;
  ID3DBlob* mprErrors = nullptr;
  hr = compile(kMprShaderSource, std::strlen(kMprShaderSource), "mpr.hlsl", nullptr, nullptr,
               "CSMain", "cs_5_0", 0, 0, &mprBlob, &mprErrors);
  if (SUCCEEDED(hr)) {
    hr = g_state.device->CreateComputeShader(mprBlob->GetBufferPointer(), mprBlob->GetBufferSize(),
                                             nullptr, &g_state.mprShader);
  }
  if (mprBlob) mprBlob->Release();
  if (FAILED(hr)) {
    g_state.mprShader = nullptr;
    if (mprErrors) {
      g_state.mprError = static_cast<const char*>(mprErrors->GetBufferPointer());
    } else {
      g_state.mprError = "compute shader compilation failed";
    }
  }
  if (mprErrors) mprErrors->Release();

  // Трассировка луча (MIP и объёмный рендер). Тоже мягко: если шейдер не
  // собрался, 3D считается на процессоре.
  ID3DBlob* traceBlob = nullptr;
  ID3DBlob* traceErrors = nullptr;
  hr = compile(pet_shader::kTraceShaderSource, std::strlen(pet_shader::kTraceShaderSource),
               "trace.hlsl", nullptr, nullptr, "CSTrace", "cs_5_0", 0, 0, &traceBlob,
               &traceErrors);
  if (SUCCEEDED(hr)) {
    hr = g_state.device->CreateComputeShader(traceBlob->GetBufferPointer(),
                                             traceBlob->GetBufferSize(), nullptr,
                                             &g_state.traceShader);
  }
  if (traceBlob) traceBlob->Release();
  if (FAILED(hr)) {
    g_state.traceShader = nullptr;
    g_state.traceError =
        traceErrors ? static_cast<const char*>(traceErrors->GetBufferPointer())
                    : "trace shader compilation failed";
  }
  if (traceErrors) traceErrors->Release();

  // Progressive Monte Carlo path tracer (Cinematic Rendering).
  ID3DBlob* cinBlob = nullptr;
  ID3DBlob* cinErrors = nullptr;
  hr = compile(pet_shader::kCinematicShaderSource, std::strlen(pet_shader::kCinematicShaderSource),
               "cinematic.hlsl", nullptr, nullptr, "CSCinematic", "cs_5_0", 0, 0, &cinBlob,
               &cinErrors);
  if (SUCCEEDED(hr)) {
    hr = g_state.device->CreateComputeShader(cinBlob->GetBufferPointer(),
                                             cinBlob->GetBufferSize(), nullptr,
                                             &g_state.cinematicShader);
  }
  if (cinBlob) cinBlob->Release();
  if (FAILED(hr)) {
    g_state.cinematicShader = nullptr;
    g_state.cinematicError =
        cinErrors ? static_cast<const char*>(cinErrors->GetBufferPointer())
                  : "cinematic shader compilation failed";
  }
  if (cinErrors) cinErrors->Release();

  // Gentle 3x3 edge-preserving bilateral denoise pass for Cinematic Rendering.
  ID3DBlob* denBlob = nullptr;
  ID3DBlob* denErrors = nullptr;
  hr = compile(pet_shader::kCinematicDenoiseShaderSource,
               std::strlen(pet_shader::kCinematicDenoiseShaderSource),
               "cinematic_denoise.hlsl", nullptr, nullptr, "CSCinematicDenoise", "cs_5_0",
               0, 0, &denBlob, &denErrors);
  if (SUCCEEDED(hr)) {
    hr = g_state.device->CreateComputeShader(denBlob->GetBufferPointer(),
                                             denBlob->GetBufferSize(), nullptr,
                                             &g_state.cinematicDenoiseShader);
  }
  if (denBlob) denBlob->Release();
  if (FAILED(hr)) g_state.cinematicDenoiseShader = nullptr;
  if (denErrors) denErrors->Release();

  // Precomputed 3D light / shadow / AO volume for interactive Cinematic Rendering.
  ID3DBlob* lvBlob = nullptr;
  ID3DBlob* lvErrors = nullptr;
  hr = compile(pet_shader::kLightVolumeShaderSource,
               std::strlen(pet_shader::kLightVolumeShaderSource), "light_volume.hlsl", nullptr,
               nullptr, "CSLightVolume", "cs_5_0", 0, 0, &lvBlob, &lvErrors);
  if (SUCCEEDED(hr)) {
    hr = g_state.device->CreateComputeShader(lvBlob->GetBufferPointer(), lvBlob->GetBufferSize(),
                                             nullptr, &g_state.lightVolumeShader);
  }
  if (lvBlob) lvBlob->Release();
  if (FAILED(hr)) g_state.lightVolumeShader = nullptr;
  if (lvErrors) lvErrors->Release();

  if (!g_state.traceParams) {
    D3D11_BUFFER_DESC traceDesc{};
    traceDesc.ByteWidth = sizeof(pet_shader::TraceParams);
    traceDesc.Usage = D3D11_USAGE_DEFAULT;
    traceDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    g_state.device->CreateBuffer(&traceDesc, nullptr, &g_state.traceParams);
  }

  if (!g_state.mprParams) {
    D3D11_BUFFER_DESC paramsDesc{};
    paramsDesc.ByteWidth = 48;
    paramsDesc.Usage = D3D11_USAGE_DEFAULT;
    paramsDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    g_state.device->CreateBuffer(&paramsDesc, nullptr, &g_state.mprParams);
  }

  D3D11_SAMPLER_DESC samplerDesc{};
  samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
  samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
  samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  samplerDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
  samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
  hr = g_state.device->CreateSamplerState(&samplerDesc, &g_state.sampler);
  if (FAILED(hr)) {
    g_state.error = "sampler creation failed";
    return false;
  }

  // Полнoэкранный треугольник задан против часовой стрелки. Растеризатор по
  // умолчанию считает такие грани задними и отсекает их — Draw не покрывал ни
  // одного пикселя, и окно оставалось цветом очистки. Отсечение выключаем.
  D3D11_RASTERIZER_DESC rasterizerDesc{};
  rasterizerDesc.FillMode = D3D11_FILL_SOLID;
  rasterizerDesc.CullMode = D3D11_CULL_NONE;
  rasterizerDesc.DepthClipEnable = TRUE;
  hr = g_state.device->CreateRasterizerState(&rasterizerDesc, &g_state.rasterizer);
  if (FAILED(hr)) {
    g_state.error = "rasterizer state creation failed";
    return false;
  }

  D3D11_BUFFER_DESC bufferDesc{};
  bufferDesc.ByteWidth = 48;   // 4 float + 4 uint + 16 bytes (invertDisplay)
  bufferDesc.Usage = D3D11_USAGE_DEFAULT;
  bufferDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  hr = g_state.device->CreateBuffer(&bufferDesc, nullptr, &g_state.constantBuffer);
  if (FAILED(hr)) {
    g_state.error = "constant buffer creation failed";
    return false;
  }
  return true;
}

bool createDevice(HWND window) {
  RECT rect{};
  GetClientRect(window, &rect);
  const UINT width = static_cast<UINT>(std::max<LONG>(rect.right - rect.left, 1));
  const UINT height = static_cast<UINT>(std::max<LONG>(rect.bottom - rect.top, 1));

  DXGI_SWAP_CHAIN_DESC swapDesc{};
  swapDesc.BufferCount = 1;
  swapDesc.BufferDesc.Width = width;
  swapDesc.BufferDesc.Height = height;
  swapDesc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  swapDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  swapDesc.OutputWindow = window;
  swapDesc.SampleDesc.Count = 1;
  swapDesc.Windowed = TRUE;
  // Классическая blt-модель: с flip-моделью back buffer нужно перепривязывать
  // после каждого Present, и на части драйверов окно остаётся чёрным.
  swapDesc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

  D3D_FEATURE_LEVEL obtained = D3D_FEATURE_LEVEL_11_0;
  UINT flags = 0;
#ifdef _DEBUG
  flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

  // CI гоняет самопроверку на WARP. Переменная PV_D3D_WARP позволяет повторить
  // этот же путь на машине с видеокартой, иначе расхождение с CI не отладить.
  const D3D_DRIVER_TYPE driver =
      GetEnvironmentVariableW(L"PV_D3D_WARP", nullptr, 0) > 0 ? D3D_DRIVER_TYPE_WARP
                                                             : D3D_DRIVER_TYPE_HARDWARE;
  HRESULT hr = D3D11CreateDeviceAndSwapChain(
      nullptr, driver, nullptr, flags, kFeatureLevels, kFeatureLevelCount,
      D3D11_SDK_VERSION, &swapDesc, &g_state.swapChain, &g_state.device, &obtained,
      &g_state.context);
  if (FAILED(hr)) {
    // Формат flip-модели не всегда доступен: пробуем классический обмен.
    swapDesc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    hr = D3D11CreateDeviceAndSwapChain(nullptr, driver, nullptr, flags,
                                       kFeatureLevels, kFeatureLevelCount, D3D11_SDK_VERSION,
                                       &swapDesc, &g_state.swapChain, &g_state.device, &obtained,
                                       &g_state.context);
  }
  if (FAILED(hr)) {
    hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, kFeatureLevels,
                                       kFeatureLevelCount, D3D11_SDK_VERSION, &swapDesc,
                                       &g_state.swapChain, &g_state.device, &obtained,
                                       &g_state.context);
  }
  if (FAILED(hr)) {
    g_state.error = "D3D11 device creation failed";
    return false;
  }

  ID3D11Texture2D* backBuffer = nullptr;
  hr = g_state.swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                    reinterpret_cast<void**>(&backBuffer));
  if (FAILED(hr) || !backBuffer) {
    g_state.error = "swap chain back buffer unavailable";
    return false;
  }
  hr = g_state.device->CreateRenderTargetView(backBuffer, nullptr, &g_state.renderTarget);
  backBuffer->Release();
  if (FAILED(hr)) {
    g_state.error = "render target creation failed";
    return false;
  }
  g_state.deviceReady = true;
  return compileShaders();
}

void resize(UINT width, UINT height) {
  if (!g_state.swapChain || width == 0 || height == 0) return;
  releaseCom(g_state.frameView);
  releaseCom(g_state.frameTexture);
  g_state.frameWidth = 0;
  g_state.frameHeight = 0;
  g_state.sliceDirty = true;
  if (g_state.renderTarget) {
    g_state.renderTarget->Release();
    g_state.renderTarget = nullptr;
  }
  g_state.context->OMSetRenderTargets(0, nullptr, nullptr);
  // FLIP_DISCARD требует нулевых размеров буфера при ResizeBuffers.
  if (FAILED(g_state.swapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0))) {
    return;
  }
  ID3D11Texture2D* backBuffer = nullptr;
  if (SUCCEEDED(g_state.swapChain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                             reinterpret_cast<void**>(&backBuffer))) &&
      backBuffer) {
    g_state.device->CreateRenderTargetView(backBuffer, nullptr, &g_state.renderTarget);
    backBuffer->Release();
  }
}

bool recreateTexture(int width, int height) {
  if (g_state.sliceView) {
    g_state.sliceView->Release();
    g_state.sliceView = nullptr;
  }
  if (g_state.sliceTexture) {
    g_state.sliceTexture->Release();
    g_state.sliceTexture = nullptr;
  }
  g_state.sliceTexWidth = 0;
  g_state.sliceTexHeight = 0;
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(width);
  desc.Height = static_cast<UINT>(height);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_R32_FLOAT;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(g_state.device->CreateTexture2D(&desc, nullptr, &g_state.sliceTexture))) {
    g_state.error = "slice texture creation failed";
    return false;
  }
  D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
  viewDesc.Format = DXGI_FORMAT_R32_FLOAT;
  viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  viewDesc.Texture2D.MipLevels = 1;
  if (FAILED(g_state.device->CreateShaderResourceView(g_state.sliceTexture, &viewDesc,
                                                      &g_state.sliceView))) {
    g_state.error = "slice view creation failed";
    return false;
  }
  g_state.sliceWidth = width;
  g_state.sliceHeight = height;
  g_state.sliceTexWidth = width;
  g_state.sliceTexHeight = height;
  return true;
}
#else
bool createDevice(HWND window) {
  if (!linuxMakeCurrent(window)) {
    g_state.error = "Could not make the OpenGL context current";
    return false;
  }
  g_state.deviceReady = g_state.init(g_state.error);
  return g_state.deviceReady;
}

void resize(UINT width, UINT height) {
  if (!width || !height) return;
  // Allocate on the next draw, using the final client size after GTK layout.
  g_state.frameWidth = g_state.frameHeight = 0;
  g_state.sliceDirty = true;
}

bool recreateTexture(int width, int height) {
  if (!glrender::allocate(g_state.sliceTexture, width, height, GL_R32F, g_state.error)) return false;
  g_state.sliceTexWidth = width;
  g_state.sliceTexHeight = height;
  return true;
}
#endif

RECT g_thresholdLabelRect{0, 0, 0, 0};
long long g_textureSerial = 0;

bool uploadSlice(int width, int height, const std::int16_t* values) {
  if (width <= 0 || height <= 0) return false;
  ++g_textureSerial;
  // t87u: сверяем с фактическими размерами D3D11-текстуры sliceTexWidth/Height,
  // а не с логическими sliceWidth/Height, которые переписывает colourTexture (фьюжн).
  // Иначе UpdateSubresource копирует верхний левый угол 512x512 в 200x200 текстуру от ПЭТ.
  if (width != g_state.sliceTexWidth || height != g_state.sliceTexHeight || !g_state.sliceTexture) {
    if (!recreateTexture(width, height)) return false;
  }
  g_state.sliceWidth = width;
  g_state.sliceHeight = height;
  // Постоянный буфер вместо новой аллокации на каждую заливку среза.
  static thread_local std::vector<float> floats;
  floats.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
  for (std::size_t i = 0; i < floats.size(); ++i) floats[i] = static_cast<float>(values[i]);
#ifdef _WIN32
  g_state.context->UpdateSubresource(g_state.sliceTexture, 0, nullptr, floats.data(),
                                     static_cast<UINT>(width) * sizeof(float), 0);
  return true;
#else
  return glrender::upload(g_state.sliceTexture, width, height, GL_RED, floats.data(), g_state.error);
#endif
}


// Цветной срез: RGB разворачиваем в RGBA (у D3D11 нет трёхканального 8-битного
// формата, который поддерживают все драйверы) и кладём в текстуру RGBA8.
bool uploadColourSlice(int width, int height, const std::uint8_t* rgb) {
  if (width <= 0 || height <= 0 || rgb == nullptr) return false;
  ++g_textureSerial;
  if (width != g_state.colourWidth || height != g_state.colourHeight || !g_state.colourTexture) {
#ifdef _WIN32
    if (g_state.colourView) {
      g_state.colourView->Release();
      g_state.colourView = nullptr;
    }
    if (g_state.colourTexture) {
      g_state.colourTexture->Release();
      g_state.colourTexture = nullptr;
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(width);
    desc.Height = static_cast<UINT>(height);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(g_state.device->CreateTexture2D(&desc, nullptr, &g_state.colourTexture))) {
      g_state.error = "colour texture creation failed";
      return false;
    }
    if (FAILED(g_state.device->CreateShaderResourceView(g_state.colourTexture, nullptr,
                                                        &g_state.colourView))) {
      g_state.error = "colour view creation failed";
      return false;
    }
#else
    if (!glrender::allocate(g_state.colourTexture, width, height, GL_RGBA8, g_state.error)) return false;
#endif
    g_state.colourWidth = width;
    g_state.colourHeight = height;
  }
#ifdef _WIN32
  std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4);
  const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  for (std::size_t i = 0; i < count; ++i) {
    rgba[i * 4] = rgb[i * 3];
    rgba[i * 4 + 1] = rgb[i * 3 + 1];
    rgba[i * 4 + 2] = rgb[i * 3 + 2];
    rgba[i * 4 + 3] = 255;
  }
  g_state.context->UpdateSubresource(g_state.colourTexture, 0, nullptr, rgba.data(),
                                     static_cast<UINT>(width) * 4, 0);
  return true;
#else
  return glrender::upload(g_state.colourTexture, width, height, GL_RGB, rgb, g_state.error);
#endif
}

// Серый срез в цветовой карте: окно/уровень применяем на процессоре, потому
// что цветной шейдер окно не считает (он отдаёт цвет как есть).
bool uploadMappedSlice(int width, int height, const std::int16_t* data,
                       pet::ColourMap map = g_state.map) {
  const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  const float lower = g_state.windowLevel - g_state.windowWidth * 0.5f;
  const float scale = 255.0f / std::max(g_state.windowWidth, 1.0f);
  std::vector<std::uint8_t> gray(count, 0);
  for (std::size_t i = 0; i < count; ++i) {
    float value = (static_cast<float>(data[i]) - lower) * scale;
    value = value < 0.0f ? 0.0f : (value > 255.0f ? 255.0f : value);
    gray[i] = static_cast<std::uint8_t>(value);
  }
  std::vector<std::uint8_t> rgb;
  pet::applyColourMap(gray.data(), gray.size(), map, rgb);
  if (rgb.size() != count * 3) return false;
  return uploadColourSlice(width, height, rgb.data());
}

// ---------------------------------------------------------------------------
// MPR: все срезы серии загружаются в 3D-текстуру, а compute-шейдер режет объём
// плоскостью. Так же это делают RadiAnt и другие вьюеры, только у них CUDA.
// ---------------------------------------------------------------------------

// sliceFor объявлен ниже: MPR-блок стоит выше, чтобы не тащить за собой
// порядок функций по всему файлу.
bool sliceFor(int index, const std::int16_t*& data, int& width, int& height, std::string& error);

// Шаг между срезами по фактическим позициям (медиана соседних разностей).
// У серий, собранных по одному файлу (ПАКС-стрим), series.sliceSpacing — это
// SliceThickness первого файла, а реальный шаг другой (перекрытие
// реконструкции, пропуски): корональный реформат от этого сплющивало.
double measuredSliceSpacing(const pet::DicomSeries& series) {
  if (series.slices.size() < 2) return 0.0;
  std::vector<double> positions;
  positions.reserve(series.slices.size());
  for (const pet::DicomSlice& slice : series.slices) positions.push_back(slice.position);
  std::sort(positions.begin(), positions.end());
  std::vector<double> deltas;
  deltas.reserve(positions.size());
  for (std::size_t i = 1; i < positions.size(); ++i) {
    const double delta = positions[i] - positions[i - 1];
    if (delta > 0.001) deltas.push_back(delta);
  }
  if (deltas.empty()) return 0.0;
  const std::size_t mid = deltas.size() / 2;
  std::nth_element(deltas.begin(), deltas.begin() + static_cast<std::ptrdiff_t>(mid), deltas.end());
  return deltas[mid];
}

float sliceSpacingMm() {
  const pet::DicomSeries& series = g_state.series;
  // Измеренное расстояние между срезами точнее тега SliceThickness: у 3D-
  // последовательностей там часто стоит 1.0 мм при реальном шаге 0.5, и
  // корональная плоскость из-за этого выглядит сплющенной.
  const double measured = measuredSliceSpacing(series);
  if (measured > 0.001) return static_cast<float>(measured);
  if (series.sliceSpacing > 0.001) return static_cast<float>(series.sliceSpacing);
  if (series.sliceThickness > 0.01) return static_cast<float>(series.sliceThickness);
  return 1.0f;
}

// Загрузка int16-вокселей в RAM без создания 3D GPU-текстуры (для измерений/порога).
bool ensureCpuVolume() {
  if (g_state.synthetic || g_state.series.slices.empty()) {
    g_state.error = "объём доступен только для открытой серии";
    return false;
  }
  const int width = g_state.series.width;
  const int height = g_state.series.height;
  const int depth = g_state.sliceCount;
  if (width <= 0 || height <= 0 || depth <= 0) {
    g_state.error = "у серии нет размеров объёма";
    return false;
  }
  const std::size_t slicePixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  const std::size_t expected = slicePixels * static_cast<std::size_t>(depth);
  if (g_state.volumeVoxels.size() == expected &&
      g_state.volumeWidth == width && g_state.volumeHeight == height &&
      g_state.volumeDepth == depth) {
    return true;
  }
  if (g_state.memoryVolume && g_state.volumeVoxels.size() == expected) {
    g_state.volumeWidth = width;
    g_state.volumeHeight = height;
    g_state.volumeDepth = depth;
    return true;
  }
  g_state.volumeVoxels.assign(expected, 0);
  for (int index = 0; index < depth; ++index) {
    const std::int16_t* data = nullptr;
    int sliceWidth = 0;
    int sliceHeight = 0;
    std::string error;
    if (!sliceFor(index, data, sliceWidth, sliceHeight, error) || !data) {
      g_state.volumeVoxels.clear();
      g_state.error = error;
      return false;
    }
    if (sliceWidth != width || sliceHeight != height) {
      g_state.volumeVoxels.clear();
      g_state.error = "срезы разного размера — объём невозможен";
      return false;
    }
    std::int16_t* voxels =
        g_state.volumeVoxels.data() + slicePixels * static_cast<std::size_t>(index);
    std::memcpy(voxels, data, slicePixels * sizeof(std::int16_t));
  }
  g_state.volumeWidth = width;
  g_state.volumeHeight = height;
  g_state.volumeDepth = depth;
  return true;
}

bool ensureVolume() {
#ifdef _WIN32
  if (g_state.volumeView) return true;
  if (!g_state.mprShader || !g_state.device || !g_state.context) return false;
#else
  if (!graphicsReady()) return false;
  if (g_state.volumeTexture) return true;
#endif
  if (g_state.synthetic || g_state.series.slices.empty()) {
    g_state.error = "MPR доступен только для открытой серии";
    return false;
  }
  const int width = g_state.series.width;
  const int height = g_state.series.height;
  const int depth = g_state.sliceCount;
  if (width <= 0 || height <= 0 || depth <= 0) {
    g_state.error = "у серии нет размеров для MPR";
    return false;
  }

  const std::size_t slicePixels = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
  const std::size_t expected = slicePixels * static_cast<std::size_t>(depth);
  std::vector<float> volume(expected, 0.0f);
  // NIfTI / memoryVolume или уже загруженный ensureCpuVolume() int16-объём.
  if (g_state.volumeVoxels.size() == expected &&
      (g_state.memoryVolume || (g_state.volumeWidth == width && g_state.volumeHeight == height &&
                                g_state.volumeDepth == depth))) {
    for (std::size_t i = 0; i < expected; ++i) {
      volume[i] = static_cast<float>(g_state.volumeVoxels[i]);
    }
  } else {
    g_state.volumeVoxels.assign(expected, 0);
    for (int index = 0; index < depth; ++index) {
      const std::int16_t* data = nullptr;
      int sliceWidth = 0;
      int sliceHeight = 0;
      std::string error;
      if (!sliceFor(index, data, sliceWidth, sliceHeight, error) || !data) {
        g_state.volumeVoxels.clear();
        g_state.error = error;
        return false;
      }
      if (sliceWidth != width || sliceHeight != height) {
        g_state.volumeVoxels.clear();
        g_state.error = "срезы разного размера — MPR невозможен";
        return false;
      }
      float* target = volume.data() + slicePixels * static_cast<std::size_t>(index);
      std::int16_t* voxels =
          g_state.volumeVoxels.data() + slicePixels * static_cast<std::size_t>(index);
      for (std::size_t i = 0; i < slicePixels; ++i) {
        target[i] = static_cast<float>(data[i]);
        voxels[i] = data[i];
      }
    }
  }

#ifdef _WIN32
  D3D11_TEXTURE3D_DESC desc{};
  desc.Width = static_cast<UINT>(width);
  desc.Height = static_cast<UINT>(height);
  desc.Depth = static_cast<UINT>(depth);
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_R32_FLOAT;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA init{};
  init.pSysMem = volume.data();
  init.SysMemPitch = static_cast<UINT>(width) * sizeof(float);
  init.SysMemSlicePitch = static_cast<UINT>(slicePixels * sizeof(float));
  if (FAILED(g_state.device->CreateTexture3D(&desc, &init, &g_state.volumeTexture))) {
    g_state.error = "не удалось создать 3D-текстуру объёма";
    return false;
  }
  D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
  viewDesc.Format = DXGI_FORMAT_R32_FLOAT;
  viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
  viewDesc.Texture3D.MipLevels = 1;
  if (FAILED(g_state.device->CreateShaderResourceView(g_state.volumeTexture, &viewDesc,
                                                      &g_state.volumeView))) {
    g_state.error = "не удалось создать view объёма";
    return false;
  }
#else
  if (!glrender::uploadVolume(g_state.volumeTexture, width, height, depth, volume.data(),
                              g_state.error)) return false;
#endif
  g_state.volumeWidth = width;
  g_state.volumeHeight = height;
  g_state.volumeDepth = depth;
  return true;
}

bool ensureMprTargets(int width, int height) {
  if (g_state.mprTexture && g_state.mprWidth == width && g_state.mprHeight == height) return true;
#ifdef _WIN32
  if (g_state.mprUav) {
    g_state.mprUav->Release();
    g_state.mprUav = nullptr;
  }
  if (g_state.mprView) {
    g_state.mprView->Release();
    g_state.mprView = nullptr;
  }
  if (g_state.mprTexture) {
    g_state.mprTexture->Release();
    g_state.mprTexture = nullptr;
  }
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(width);
  desc.Height = static_cast<UINT>(height);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_R32_FLOAT;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
  if (FAILED(g_state.device->CreateTexture2D(&desc, nullptr, &g_state.mprTexture))) {
    g_state.error = "не удалось создать текстуру MPR";
    return false;
  }
  D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
  viewDesc.Format = DXGI_FORMAT_R32_FLOAT;
  viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  viewDesc.Texture2D.MipLevels = 1;
  if (FAILED(g_state.device->CreateShaderResourceView(g_state.mprTexture, &viewDesc,
                                                      &g_state.mprView))) {
    g_state.error = "не удалось создать view MPR";
    return false;
  }
  D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
  uavDesc.Format = DXGI_FORMAT_R32_FLOAT;
  uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
  if (FAILED(g_state.device->CreateUnorderedAccessView(g_state.mprTexture, &uavDesc,
                                                       &g_state.mprUav))) {
    g_state.error = "не удалось создать UAV для MPR";
    return false;
  }
#else
  if (!glrender::allocate(g_state.mprTexture, width, height, GL_R32F, g_state.error)) return false;
#endif
  g_state.mprWidth = width;
  g_state.mprHeight = height;
  return true;
}

// Ось объёма (0 — ширина, 1 — высота, 2 — глубина), которая лучше всего
// совпадает с осью пациента: 0 — L-R, 1 — A-P, 2 — H-F (DICOM LPS).
struct CartAxis {
  int axis = 0;
  int sign = 1;
};

CartAxis mapPatientAxis(const pet::DicomSeries& series, int patientAxis) {
  CartAxis result;
  const double axes[3][3] = {{series.rowDirection[0], series.rowDirection[1], series.rowDirection[2]},
                             {series.columnDirection[0], series.columnDirection[1],
                              series.columnDirection[2]},
                             {series.normalDirection[0], series.normalDirection[1],
                              series.normalDirection[2]}};
  double best = 0.0;
  for (int axis = 0; axis < 3; ++axis) {
    const double dot = axes[axis][patientAxis];
    if (std::fabs(dot) > std::fabs(best)) {
      best = dot;
      result.axis = axis;
      result.sign = dot >= 0.0 ? 1 : -1;
    }
  }
  return result;
}

CartAxis mapPatientAxis(int patientAxis) {
  return mapPatientAxis(g_state.series, patientAxis);
}

int axisSize(int axis) {
  if (axis == 0) return g_state.volumeWidth;
  if (axis == 1) return g_state.volumeHeight;
  return g_state.volumeDepth;
}

int mprSliceCount() {
  if (g_state.viewMode == 0) return 0;
  // Ось, перпендикулярная плоскости среза: аксиальная — H-F, корональная —
  // A-P, сагиттальная — L-R.
  const int patientAxis = g_state.viewMode == 1 ? 2 : (g_state.viewMode == 2 ? 1 : 0);
  return axisSize(mapPatientAxis(patientAxis).axis);
}

// Раскладка осей для выбранной плоскости. Одна и та же у compute-шейдера
// MPR и у процессорного фьюжна, иначе ПЭТ ляжет мимо реформатированного КТ.
struct MprAxes {
  int fixedAxis = 0;
  CartAxis u;
  CartAxis v;
  bool vFlip = false;
};

MprAxes mprAxes(const pet::DicomSeries& series, int viewMode) {
  const CartAxis leftRight = mapPatientAxis(series, 0);
  const CartAxis anteriorPosterior = mapPatientAxis(series, 1);
  const CartAxis headFoot = mapPatientAxis(series, 2);
  MprAxes result;
  if (viewMode == 1) {        // аксиальная: плоскость L-R × A-P
    result.fixedAxis = headFoot.axis;
    result.u = leftRight;
    result.v = anteriorPosterior;
  } else if (viewMode == 2) { // корональная: L-R × H-F
    result.fixedAxis = anteriorPosterior.axis;
    result.u = leftRight;
    result.v = headFoot;
    result.vFlip = result.v.sign > 0;   // на экране вертикаль растёт вниз
  } else {                    // сагиттальная: A-P × H-F
    result.fixedAxis = leftRight.axis;
    result.u = anteriorPosterior;
    result.v = headFoot;
    result.vFlip = result.v.sign > 0;
  }
  return result;
}

MprAxes mprAxes(int viewMode) { return mprAxes(g_state.series, viewMode); }

float axisSpacing(int axis) {
  const float spacingX = g_state.series.columnSpacing > 0.001
                             ? static_cast<float>(g_state.series.columnSpacing) : 1.0f;
  const float spacingY = g_state.series.pixelSpacing > 0.001
                             ? static_cast<float>(g_state.series.pixelSpacing) : spacingX;
  const float spacingZ = sliceSpacingMm();
  if (axis == 0) return spacingX;
  if (axis == 1) return spacingY;
  return spacingZ;
}

bool dispatchMpr() {
  if (g_state.viewMode == 0) return true;
  if (!g_state.mprShader) {
    g_state.error = g_state.mprError.empty()
                        ? "compute-шейдер MPR недоступен на этой видеокарте"
                        : g_state.mprError;
    return false;
  }
  if (!ensureVolume()) return false;
  // Счётчик срезов известен только теперь: до построения объёма он был нулём,
  // и MPR открывался на первом срезе — почти пустом.
  if (g_state.mprCenterPending) {
    g_state.mprIndex = std::max(mprSliceCount() / 2, 0);
    g_state.mprCenterPending = false;
  }

  const MprAxes axes = mprAxes(g_state.viewMode);
  const int fixedAxis = axes.fixedAxis;
  const CartAxis u = axes.u;
  const CartAxis v = axes.v;
  const bool vFlip = axes.vFlip;

  const int outWidth = axisSize(u.axis);
  const int outHeight = axisSize(v.axis);
  if (!ensureMprTargets(outWidth, outHeight)) return false;
  g_state.viewPixelWidth = axisSpacing(u.axis);
  g_state.viewPixelHeight = axisSpacing(v.axis);

  const int limit = axisSize(fixedAxis);
  g_state.mprIndex = std::clamp(g_state.mprIndex, 0, std::max(limit - 1, 0));

  struct MprParams {
    UINT fixedAxis;
    UINT uAxis;
    UINT vAxis;
    UINT uFlip;
    UINT vFlip;
    UINT sliceIndex;
    UINT outWidth;
    UINT outHeight;
    UINT volumeWidth;
    UINT volumeHeight;
    UINT volumeDepth;
    UINT padding;
  } params{static_cast<UINT>(fixedAxis),
           static_cast<UINT>(u.axis),
           static_cast<UINT>(v.axis),
           static_cast<UINT>(u.sign < 0 ? 1 : 0),
           static_cast<UINT>(vFlip ? 1 : 0),
           static_cast<UINT>(g_state.mprIndex),
           static_cast<UINT>(outWidth),
           static_cast<UINT>(outHeight),
           static_cast<UINT>(g_state.volumeWidth),
           static_cast<UINT>(g_state.volumeHeight),
           static_cast<UINT>(g_state.volumeDepth),
           0};
#ifdef _WIN32
  g_state.context->UpdateSubresource(g_state.mprParams, 0, nullptr, &params, 0, 0);
  g_state.context->CSSetShader(g_state.mprShader, nullptr, 0);
  g_state.context->CSSetConstantBuffers(0, 1, &g_state.mprParams);
  g_state.context->CSSetShaderResources(0, 1, &g_state.volumeView);
  g_state.context->CSSetSamplers(0, 1, &g_state.sampler);
  g_state.context->CSSetUnorderedAccessViews(0, 1, &g_state.mprUav, nullptr);
  g_state.context->Dispatch((static_cast<UINT>(outWidth) + 7) / 8,
                            (static_cast<UINT>(outHeight) + 7) / 8, 1);
  // UAV обязательно отвязать: иначе текстуру нельзя читать как SRV.
  ID3D11UnorderedAccessView* none = nullptr;
  g_state.context->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
  g_state.context->CSSetShader(nullptr, nullptr, 0);
  return true;
#else
  static_assert(sizeof(params) == 48);
  return g_state.dispatch(g_state.mprShader, params, g_state.mprTexture, GL_R32F,
                          outWidth, outHeight, g_state.error);
#endif
}

// Цели трассировки: картинка в формате с плавающей точкой. RGBA8 для UAV
// поддерживается не всеми драйверами, а float — обязательно.
bool ensureTraceTargets(int width, int height) {
#ifdef _WIN32
  if (g_state.traceView && g_state.traceWidth == width && g_state.traceHeight == height) {
    return true;
  }
  if (g_state.cinematicAccumUav) {
    g_state.cinematicAccumUav->Release();
    g_state.cinematicAccumUav = nullptr;
  }
  if (g_state.cinematicAccumBuffer) {
    g_state.cinematicAccumBuffer->Release();
    g_state.cinematicAccumBuffer = nullptr;
  }
  if (g_state.traceUav) {
    g_state.traceUav->Release();
    g_state.traceUav = nullptr;
  }
  if (g_state.traceView) {
    g_state.traceView->Release();
    g_state.traceView = nullptr;
  }
  if (g_state.traceTexture) {
    g_state.traceTexture->Release();
    g_state.traceTexture = nullptr;
  }
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(width);
  desc.Height = static_cast<UINT>(height);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(g_state.device->CreateTexture2D(&desc, nullptr, &g_state.traceTexture))) return false;
  if (FAILED(g_state.device->CreateShaderResourceView(g_state.traceTexture, nullptr,
                                                      &g_state.traceView))) {
    return false;
  }
  if (FAILED(g_state.device->CreateUnorderedAccessView(g_state.traceTexture, nullptr,
                                                       &g_state.traceUav))) {
    return false;
  }
  D3D11_BUFFER_DESC accDesc{};
  accDesc.ByteWidth = static_cast<UINT>(width) * static_cast<UINT>(height) * 16u;
  accDesc.Usage = D3D11_USAGE_DEFAULT;
  accDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
  accDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
  accDesc.StructureByteStride = 16u;
  if (SUCCEEDED(g_state.device->CreateBuffer(&accDesc, nullptr, &g_state.cinematicAccumBuffer))) {
    D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
    uavDesc.Format = DXGI_FORMAT_UNKNOWN;
    uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uavDesc.Buffer.FirstElement = 0;
    uavDesc.Buffer.NumElements = static_cast<UINT>(width) * static_cast<UINT>(height);
    g_state.device->CreateUnorderedAccessView(g_state.cinematicAccumBuffer, &uavDesc,
                                              &g_state.cinematicAccumUav);
  }
#else
  if (g_state.traceTexture && g_state.cinematicAccumTexture &&
      g_state.traceWidth == width && g_state.traceHeight == height) return true;
  if (!glrender::allocate(g_state.traceTexture, width, height, GL_RGBA32F, g_state.error)) return false;
  if (!glrender::allocate(g_state.cinematicAccumTexture, width, height, GL_RGBA32F, g_state.error)) return false;
#endif
  g_state.traceWidth = width;
  g_state.traceHeight = height;
  return true;
}

#include "viewer_3d_render.hpp"
// Панель серий в духе RadiAnt: список серий исследования слева, клик меняет
// основную серию, перетаскивание на кадр (или ПКМ) подключает серию поверх.
// Список и миниатюры кэшируются: сканирование папки при каждом кадре было бы
// слишком дорогим, а DICOMDIR читается один раз.
constexpr int kSeriesPanelWidth = 228;
constexpr int kSeriesRowHeight = 76;
constexpr int kSeriesHeaderHeight = 34;
constexpr int kSeriesThumb = 46;

struct SeriesPanel {
  bool visible = false;
  std::string root;                  // папка или DICOMDIR, откуда взят список
  // Корень, для которого список реально построен: root меняется до refresh,
  // и сравнение с ним пропускало пересканирование новой папки.
  std::string listedRoot;
  std::vector<pet::SeriesRecord> records;
  std::vector<std::vector<std::uint8_t>> thumbs;  // BGR, kSeriesThumb²
  int selected = -1;                // основная серия
  int fusion = -1;                  // серия поверх
  int hover = -1;
  int scroll = 0;
  int drag = -1;
  bool dragMoved = false;
  POINT dragFrom{0, 0};
  POINT dragPos{0, 0};
  std::vector<RECT> rows;            // по индексу записи, в координатах окна
  RECT bounds{0, 0, 0, 0};
  RECT closeRect{0, 0, 0, 0};
  std::string error;
};
SeriesPanel g_seriesPanel;  // определение состояния панели серий

// Всплывающий выбор раскладки (как в RadiAnt): сетка 3x3 ячеек, наведение
// подсвечивает выбранную таблицу окон, клик применяет её.
struct LayoutPopup {
  bool visible = false;
  int hover = -1;
  RECT bounds{0, 0, 0, 0};
  RECT cells[9]{};
};
LayoutPopup g_layoutPopup;
void toggleLayoutPopup();
void placeCursor3d(int pane, int x, int y);


// 3D-курсор: точка в мм пациента и синхронизация срезов всех плоскостей.
struct Cursor3d {
  bool visible = false;
  double mm[3] = {0, 0, 0};
  // Пространство пациента, где поставлен курсор: крестик рисуется только на
  // панелях с той же геометрией, иначе после открытия другой серии в соседнем
  // окне он уезжал в чужие панели и за пределы окна.
  bool hasSpace = false;
  pet::VolumeGrid grid;
  pet::DicomSeries series;
  // Панель, где поставлен курсор: во вкладке «Коррегистрация» точка mm лежит
  // в системе этой панели и переносится в остальные через linkParams (t72u).
  int sourcePane = -1;
};
Cursor3d g_cursor3d;

// Перетаскивание картинки / масштаба: не создаёт аннотацию-черновик.
bool g_navDragging = false;
bool g_rbuttonZoom = false;  // ПКМ всегда зум, даже если активен Pan
int g_navStartX = 0, g_navStartY = 0;
float g_navPanX = 0.0f, g_navPanY = 0.0f, g_navZoom = 1.0f;


bool loadFusionSeries(const std::wstring& path, std::string& error,
                      const std::string& preferredUid = {},
                      const std::vector<std::string>* files = nullptr);
void resetViewForNewStudy();
void preparePanesForSeries();
bool openSeries(const std::wstring& path, bool quiet, pet::ScanProgress progress = {},
                const std::string& preferredUid = {},
                const std::vector<std::string>* files = nullptr, bool keepLayout = false);

int seriesPanelIndex(const std::string& uid) {
  if (uid.empty()) return -1;
  for (std::size_t i = 0; i < g_seriesPanel.records.size(); ++i) {
    if (g_seriesPanel.records[i].uid == uid) return static_cast<int>(i);
  }
  return -1;
}

// Папка исследования: для файла среза это его каталог, для DICOMDIR — сам файл.
std::wstring seriesRoot(const std::wstring& path) {
  std::error_code code;
  const auto given = nativePath(path);
  if (std::filesystem::is_directory(given, code)) return path;
  std::wstring name = widePath(given.filename());
  for (wchar_t& ch : name) {
    if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
  }
  if (name == L"dicomdir") return path;
  return widePath(given.parent_path());
}

// Миниатюра первого среза серии: по одному файлу на серию, только при
// обновлении списка. DIB для StretchDIBits с положительной biHeight хранится
// снизу вверх.
std::vector<std::uint8_t> seriesThumbnail(const std::string& path) {
  if (pathLooksLikeNiftiW(widen(path))) {
    pet::NiftiVolume nifti;
    std::string error;
    if (!pet::loadNiftiFile(path, nifti, error) || !nifti.valid()) return {};
    const int w = nifti.dim[0], h = nifti.dim[1], d = nifti.dim[2];
    if (w <= 0 || h <= 0 || d <= 0) return {};
    const int z = d / 2;
    const std::size_t base = static_cast<std::size_t>(z) * static_cast<std::size_t>(w) * h;
    double low = 1e300, high = -1e300;
    const int stride = std::max(1, (w * h) / 20000);
    for (int k = 0; k < w * h; k += stride) {
      const float v = nifti.values[base + static_cast<std::size_t>(k)];
      if (!std::isfinite(v)) continue;
      low = std::min(low, static_cast<double>(v));
      high = std::max(high, static_cast<double>(v));
    }
    if (!(high > low)) high = low + 1.0;
    const int size = kSeriesThumb;
    std::vector<std::uint8_t> out(static_cast<std::size_t>(size) * size * 3, 16);
    for (int y = 0; y < size; ++y) {
      const int sy = std::min(h - 1, y * h / size);
      for (int x = 0; x < size; ++x) {
        const int sx = std::min(w - 1, x * w / size);
        const float v = nifti.values[base + static_cast<std::size_t>(sy) * w + sx];
        double level = std::isfinite(v) ? (static_cast<double>(v) - low) / (high - low) : 0.0;
        const std::uint8_t value =
            static_cast<std::uint8_t>(std::clamp(level, 0.0, 1.0) * 255.0);
        const std::size_t target =
            (static_cast<std::size_t>(size - 1 - y) * size + x) * 3;
        out[target] = value;
        out[target + 1] = value;
        out[target + 2] = value;
      }
    }
    return out;
  }
  pet::DicomPixels pixels;
  pet::DicomSeries dummy;
  std::string error;
  if (!pet::loadDicomSlice(path, dummy, pixels, error) || pixels.width <= 0 ||
      pixels.height <= 0) {
    return {};
  }
  const int size = kSeriesThumb;
  std::vector<std::uint8_t> out(static_cast<std::size_t>(size) * size * 3, 16);
  double low = 0.0, high = 1.0;
  if (!pixels.color) {
    low = 1e12;
    high = -1e12;
    const std::size_t step = std::max<std::size_t>(1, pixels.hu.size() / 20000);
    for (std::size_t i = 0; i < pixels.hu.size(); i += step) {
      low = std::min(low, static_cast<double>(pixels.hu[i]));
      high = std::max(high, static_cast<double>(pixels.hu[i]));
    }
    if (high - low < 1e-6) high = low + 1.0;
  }
  for (int y = 0; y < size; ++y) {
    const int sy = std::min(pixels.height - 1, y * pixels.height / size);
    for (int x = 0; x < size; ++x) {
      const int sx = std::min(pixels.width - 1, x * pixels.width / size);
      const std::size_t source = static_cast<std::size_t>(sy) * pixels.width + sx;
      double level = 0.0;
      if (pixels.color) {
        if (source * 3 + 2 < pixels.rgb.size()) {
          level = (static_cast<double>(pixels.rgb[source * 3]) +
                   pixels.rgb[source * 3 + 1] + pixels.rgb[source * 3 + 2]) / 3.0;
        }
      } else if (source < pixels.hu.size()) {
        level = (static_cast<double>(pixels.hu[source]) - low) / (high - low);
        level = std::clamp(level, 0.0, 1.0) * 255.0;
      }
      const std::uint8_t value = static_cast<std::uint8_t>(std::clamp(level, 0.0, 255.0));
      const std::size_t target =
          (static_cast<std::size_t>(size - 1 - y) * size + x) * 3;
      out[target] = value;
      out[target + 1] = value;
      out[target + 2] = value;
    }
  }
  return out;
}

std::size_t g_thumbPending = 0;
bool refreshSeriesList(const std::wstring& path, bool rescan = true);
void applySeriesSelection(int index, bool asFusion, bool newPane = false);
void applySeriesToPane(int index, int pane);
void openSeriesInNewPane(int index);
extern int g_activePane;
void fusePetOntoPane(int index, int pane);
void setWindowLevelFromSeries();

void toggleSeriesPanel() {
  const bool wasVisible = g_seriesPanel.visible;
  if (!wasVisible) {
    if (g_seriesPanel.records.empty() && !g_seriesPanel.root.empty()) {
      refreshSeriesList(widen(g_seriesPanel.root));
    }
  }
  g_seriesPanel.visible = !wasVisible;
  g_seriesPanel.hover = -1;
  g_seriesPanel.drag = -1;
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

bool refreshSeriesList(const std::wstring& path, bool rescan) {
  const std::wstring root = seriesRoot(path);
  const std::string rootUtf8 = narrow(root);
  // Открытие серии внутри уже перечисленного корня не должно пересканировать
  // папку и заново декодировать миниатюры: на большом исследовании это и
  // вешало окно на клике по строке списка.
  if (!rescan && !g_seriesPanel.records.empty() && g_seriesPanel.listedRoot == rootUtf8) {
    g_seriesPanel.selected = seriesPanelIndex(g_state.series.seriesInstanceUid);
    g_seriesPanel.fusion =
        g_state.fusionLoaded ? seriesPanelIndex(g_state.fusionSeries.seriesInstanceUid) : -1;
    g_state.sliceDirty = true;
    return true;
  }
  std::vector<pet::SeriesRecord> records;
  std::string error;
  const bool listed = pet::listDicomSeries(rootUtf8, records, error);
  g_seriesPanel.root = rootUtf8;
  g_seriesPanel.listedRoot = listed ? rootUtf8 : std::string();
  g_seriesPanel.error = listed ? std::string() : error;
  g_seriesPanel.records = listed ? std::move(records) : std::vector<pet::SeriesRecord>{};
  g_seriesPanel.thumbs.clear();
  g_seriesPanel.thumbs.resize(g_seriesPanel.records.size());
  g_thumbPending = 0;
  g_seriesPanel.selected = seriesPanelIndex(g_state.series.seriesInstanceUid);
  g_seriesPanel.fusion =
      g_state.fusionLoaded ? seriesPanelIndex(g_state.fusionSeries.seriesInstanceUid) : -1;
  g_seriesPanel.rows.clear();
  g_seriesPanel.scroll = 0;
  g_seriesPanel.drag = -1;
  g_seriesPanel.hover = -1;
  g_seriesPanel.visible = true;
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
  return listed;
}

void openSeriesInSecondPane(bool petOnly);


// Split хранит в записи синтетический uid "<исходный>.splitN", чтобы строки
// отличались. В файлах uid исходный, поэтому для чтения берём его.
std::string scanUidForRecord(const std::string& uid) {
  const std::size_t at = uid.rfind(".split");
  if (at != std::string::npos && at > 0) {
    bool digits = at + 6 < uid.size();
    for (std::size_t i = at + 6; i < uid.size(); ++i) {
      if (uid[i] < '0' || uid[i] > '9') digits = false;
    }
    if (digits) return uid.substr(0, at);
  }
  if (uid.rfind("split.", 0) == 0) return {};
  return uid;
}

void applySeriesSelection(int index, bool asFusion, bool newPane) {
  if (index < 0 || index >= static_cast<int>(g_seriesPanel.records.size())) return;
  const pet::SeriesRecord& record = g_seriesPanel.records[static_cast<std::size_t>(index)];
  // UTF-8 -> UTF-16 для кириллицы в путях Windows.
  const std::wstring root = widen(g_seriesPanel.root);
  std::string error;
  if (asFusion) {
    const bool niftiFusion = record.modality == "NIfTI" || pathLooksLikeNiftiW(widen(record.firstPath));
    if (!niftiFusion && record.uid.empty()) {
      showWarning(g_state.window, "у серии нет SeriesInstanceUID", L"Aegleum: фьюжн");
      return;
    }
    if (newPane) {
      const std::wstring fusionPath = niftiFusion ? widen(record.firstPath) : root;
      if (loadFusionSeries(fusionPath, error, scanUidForRecord(record.uid), &record.files)) {
        g_seriesPanel.fusion = index;
        openSeriesInSecondPane(true);
        g_state.sliceDirty = true;
      } else {
        showWarning(g_state.window, error, L"Aegleum: фьюжн");
      }
    } else {
      // Правый клик по серии накладывает её на активное окно, а не на все.
      fusePetOntoPane(index, g_activePane);
    }
  } else {
    const bool niftiRec = record.modality == "NIfTI" || pathLooksLikeNiftiW(widen(record.firstPath));
    if (niftiRec) {
      // NIfTI — такая же серия списка: кладём её в активное окно (Ctrl+клик —
      // в новое), не сбрасывая остальные серии и раскладку.
      if (newPane) {
        openSeriesInNewPane(index);
      } else {
        applySeriesToPane(index, g_activePane);
      }
      g_seriesPanel.selected = index;
      g_state.sliceDirty = true;
    } else {
      const std::wstring target = record.uid.empty() ? widen(record.firstPath) : root;
      const bool opened = openSeries(target, false, {}, scanUidForRecord(record.uid), &record.files, true);
      if (opened) {
        g_seriesPanel.selected = index;
        if (newPane) openSeriesInSecondPane(false);
      }
    }
  }
  InvalidateRect(g_state.window, nullptr, FALSE);
}

bool loadFusionSeries(const std::wstring& path, std::string& error,
                      const std::string& preferredUid, const std::vector<std::string>* files) {
  // NIfTI как второй объём фьюжена — без DICOM.
  if (pathLooksLikeNiftiW(path) ||
      (files && files->size() == 1 && pet::isNiftiPath(files->front()))) {
    const std::string niftiPath = (files && !files->empty()) ? files->front() : narrow(path);
    pet::NiftiVolume nifti;
    if (!pet::loadNiftiFile(niftiPath, nifti, error)) return false;
    pet::NiftiViewerVolume packed;
    if (!pet::niftiToViewerVolume(nifti, niftiPath, packed, error)) return false;
    g_state.fusionSeries = std::move(packed.series);
    pet::fillVolumeGeometry(g_state.fusionSeries, g_state.fusionSeries.width,
                            g_state.fusionSeries.height,
                            static_cast<int>(g_state.fusionSeries.slices.size()),
                            g_state.fusionVolume);
    g_state.fusionVolume.voxels = std::move(packed.voxels);
  } else {
    if (!pet::scanDicom(narrow(path), g_state.fusionSeries, error, {}, preferredUid, files)) {
      return false;
    }
    if (!pet::buildVolumeGrid(g_state.fusionSeries, g_state.fusionVolume, error)) return false;
  }
  g_state.fusionLoaded = true;
  g_state.fusionVisible = true;
  if (g_state.map == pet::ColourMap::Gray) g_state.map = pet::ColourMap::HotIron;
  ++g_frameEpoch;
  g_state.suv = pet::calibrateSuv(g_state.fusionSeries.pet);
  g_state.suvLbm =
      pet::calibrateSuv(g_state.fusionSeries.pet, pet::SuvNormalization::LeanBodyMass);
  // Объём хранится в int16: активность выше 32767 (после Rescale) упирается
  // в потолок, и SUVmax молча занижается. Лучше сказать это прямо.
  if (std::find(g_state.fusionVolume.voxels.begin(), g_state.fusionVolume.voxels.end(),
                static_cast<std::int16_t>(32767)) != g_state.fusionVolume.voxels.end()) {
    if (!g_state.suv.note.empty()) g_state.suv.note += "; ";
    g_state.suv.note += "значения ПЭТ обрезаны по 32767: SUVmax может быть занижен";
  }
  g_state.suvMode = g_state.suv.available ? kSuvBw : kSuvRaw;
  g_seriesPanel.fusion = seriesPanelIndex(g_state.fusionSeries.seriesInstanceUid);
  return true;
}

// ПЭТ, один раз пересчитанный в сетку текущей серии. Прокрутка тогда читает
// готовый срез, а не делает трилинейную выборку на каждый пиксель каждого окна.
struct FusionAlignSlot {
  std::string baseUid;
  const std::int16_t* pet = nullptr;
  int width = 0;
  int height = 0;
  int depth = 0;
  double origin[3] = {0, 0, 0};
  pet::ResampledVolume volume;
};
constexpr int kMaxPanes = 9;
FusionAlignSlot g_fusionAlign[kMaxPanes];
int g_fusionAlignCursor = 0;

const pet::ResampledVolume* alignedPetFor(const pet::VolumeGrid& ct) {
  if (!g_state.fusionLoaded || g_state.fusionVolume.empty() || ct.width <= 0 || ct.height <= 0 ||
      ct.depth <= 0) {
    return nullptr;
  }
  const std::size_t voxels = static_cast<std::size_t>(ct.width) *
                             static_cast<std::size_t>(ct.height) *
                             static_cast<std::size_t>(ct.depth);
  // Выше этого порога совмещённый объём уже сотни мегабайт: листаем срез
  // напрямую, не держа вторую копию всего тела.
  if (voxels > 180000000ull) return nullptr;
  const std::int16_t* pet = g_state.fusionVolume.voxels.data();
  for (const FusionAlignSlot& slot : g_fusionAlign) {
    if (slot.pet == pet && slot.baseUid == g_state.series.seriesInstanceUid &&
        slot.width == ct.width && slot.height == ct.height && slot.depth == ct.depth &&
        std::fabs(slot.origin[0] - ct.origin[0]) < 1e-3 &&
        std::fabs(slot.origin[1] - ct.origin[1]) < 1e-3 &&
        std::fabs(slot.origin[2] - ct.origin[2]) < 1e-3 && !slot.volume.empty()) {
      return &slot.volume;
    }
  }
  FusionAlignSlot& slot = g_fusionAlign[g_fusionAlignCursor];
  g_fusionAlignCursor = (g_fusionAlignCursor + 1) % kMaxPanes;
  if (!pet::resampleOnto(g_state.fusionVolume, ct, slot.volume)) return nullptr;
  slot.baseUid = g_state.series.seriesInstanceUid;
  slot.pet = pet;
  slot.width = ct.width;
  slot.height = ct.height;
  slot.depth = ct.depth;
  for (int i = 0; i < 3; ++i) slot.origin[i] = ct.origin[i];
  return &slot.volume;
}

// Срез КТ с наложением ПЭТ. В стеке срезов плоскость исходная (ось 2),
// в MPR — та же раскладка осей, что у compute-шейдера: так фьюжн
// реформатируется вместе с анатомией, а не остаётся на аксиальном кадре.

// g_activeSeriesPane объявлен ниже вместе с PaneSeries; здесь — для sliceFor/фьюжна.
extern int g_activeSeriesPane;
void paneWindowLevel(int pane, double& w, double& l);

// Панель корегистрации: выбор фиксированной/двигаемой серии, вычитание, соседнее окно.
struct CoregPanel {
  bool visible = false;
  bool compact = false;
  int uiMode = 0;
  int fixedRecord = -1;
  int movingRecord = -1;
  bool subtract = false;
  bool withPetFusion = true;
  double subtractThreshold = 0.20;
  double subtractRange = 1.0;     // t73u: масштаб шкалы Δ (W/L по горизонтали)
  int subtractMap = 0;            // t74: палитра карты вычитания (SubtractColour)
  int metricMode = 0;             // 0=Авто, 1=NCC, 2=NMI
  int subtractMode = 1;           // 0=Сырой (Raw), 1=Норм (RobustNorm), 2=Окно (Windowed)
  bool subtractModeUserSet = false;
  int subtractSlab = 1;           // 1, 3 или 5 срезов усреднения по нормали
  pet::CoregReport lastReport{};
  bool hasReport = false;
  // «Форточка» (reveal window): показывает совмещённую серию B' внутри окна.
  bool revealActive = false;
  double revealNormX = 0.5;
  double revealNormY = 0.5;
  double revealSizeFrac = 0.34;
  bool revealDragging = false;
  // Ручная подгонка серии B в текущей плоскости («Двигать B»).
  bool manualAlignMode = false;
  bool manualDragging = false;
  bool manualRotating = false;
  int manualDragStartX = 0;
  int manualDragStartY = 0;
  pet::FusionParams manualStartParams{};
  bool subtractHud = false;       // показывать Δ-диапазон/порог во время W/L
  bool subtractWlDrag = false;
  double subtractDragRange = 1.0;
  double subtractDragThreshold = 0.20;
  int subtractDisplayPane = -1;
  int pendingWorkflow = 0;
  bool applyNeighbor = false;
  bool compareMode = true;
  bool neighborReady = false;
  bool linkActive = false;
  pet::FusionParams linkParams{};
  double linkCenter[3] = {0.0, 0.0, 0.0};
  RECT bounds{};
  RECT tabCompareRect{};
  RECT tabSubtractRect{};
  RECT fixedRow{};
  RECT movingRow{};
  RECT swapRect{};
  RECT fuseCheckRect{};
  RECT primaryRect{};
  RECT thrMinusRect{};
  RECT thrPlusRect{};
  RECT mapRect{};
  RECT closeRect{};
  RECT statusRect{};
  RECT badgeReanchorRect{};
  RECT badgeSettingsRect{};
  RECT badgeResetRect{};
  RECT metricRect{};
  RECT subModeRect{};
  RECT slabRect{};
  RECT revealRect{};
  RECT manualRect{};
  // Отклик кнопок вкладки/полоски (t68u): hover + press.
  int chromeHover = -1;   // id кнопки под курсором, -1 = нет
  int chromePress = -1;   // id зажатой кнопки
  bool busy = false;      // идёт расчёт — primary показывает «Идёт расчёт…»
  RECT runRect{};
  RECT subtractRect{};
  RECT neighborRect{};
  RECT compareRect{};
  std::wstring status;
  pet::VolumeGrid fixedGrid;
  pet::VolumeGrid movingGrid;
  pet::VolumeGrid subtractOldPet;
  pet::VolumeGrid subtractNewPet;
  bool subtractPetsReady = false;
  // Слоты A/B, которые выбрал пользователь до корегистрации (для ПЭТ-пары
  // регистрировалась анатомия, а вычитание должно вернуться к этим сериям).
  int subtractSlotA = -1;
  int subtractSlotB = -1;
  // Какие серии (UID) соответствуют текущему linkParams — чтобы не применить
  // старый transform к другой паре серий.
  std::string linkFixedUid;
  std::string linkMovingUid;
  pet::ResampledVolume aligned;
  int alignedSliceCount = 0;
  int fixedPane = 0;
  int movingPane = 1;
};
CoregPanel g_coreg;
std::vector<std::int16_t> g_coregSliceBuf;

/* Vol3dPanel moved earlier (before dispatchTrace) */

void openCoregPanel();
void closeCoregPanel();
void toggleCoregSubtract();
void runCoregistrationTool();
void resetCoregistration();
void coregSmartAutoSelect();
void coregEnsureRecordsDistinct();
void runCompareWorkflow();
void runSubtractWorkflow();
void finishCompareWorkflow();
void clearPaneFusionSlot(int pane);
void finishSubtractWorkflow();
void drawCoregSubtractLegend(HDC dc, int width, int height);
void drawCoregPanel(HDC dc, int width, int height);
bool handleCoregPanelClick(int x, int y);
int coregChromeHitId(int x, int y);
std::wstring liveViewIsolationFingerprint();


// Общая подготовка вычитания для стека и MPR (t74): какие объёмы, какие
// параметры, в каком срезе fixed смотреть (для стекового пути).
struct SubtractSetup {
  const pet::VolumeGrid* fixed = nullptr;
  const pet::VolumeGrid* moving = nullptr;
  pet::FusionParams params{};
  pet::SubtractParams sp{};
  const pet::ResampledVolume* aligned = nullptr;
  int subSlice = 0;
  bool ok = false;
  std::string error;
};

SubtractSetup prepareSubtract(const pet::VolumeGrid& ct, int refSlice) {
  SubtractSetup out;
  out.sp.signedDiff = true;
  out.sp.noiseThreshold = g_coreg.subtractThreshold;
  out.sp.displayScaleFactor = g_coreg.subtractRange;
  out.sp.underlayBright = 0.38;
  out.sp.colour = static_cast<pet::SubtractColour>(std::clamp(g_coreg.subtractMap, 0, 3));
  out.params = g_state.fusionParams;
  out.subSlice = std::clamp(refSlice, 0, std::max(ct.depth - 1, 0));

  const pet::VolumeGrid* petOld =
      g_coreg.subtractPetsReady && !g_coreg.subtractOldPet.empty() ? &g_coreg.subtractOldPet
                                                                   : nullptr;
  const pet::VolumeGrid* petNew =
      g_coreg.subtractPetsReady && !g_coreg.subtractNewPet.empty() ? &g_coreg.subtractNewPet
                                                                   : nullptr;
  const int zRef = std::clamp(refSlice, 0, std::max(ct.depth - 1, 0));
  auto mapSlice = [&](const pet::VolumeGrid& vol) {
    double mm[3] = {0, 0, 0};
    pet::volumePointMm(ct, ct.width / 2, ct.height / 2, zRef, mm);
    double vox[3] = {0, 0, 0};
    if (pet::volumeIndex(vol, mm, vox)) {
      out.subSlice = std::clamp(static_cast<int>(std::llround(vox[2])), 0,
                                std::max(vol.depth - 1, 0));
    } else {
      out.subSlice = std::clamp(refSlice, 0, std::max(vol.depth - 1, 0));
    }
  };

  auto copyLinkPivot = [&]() {
    if (g_coreg.linkActive) {
      out.sp.hasPivot = true;
      for (int i = 0; i < 3; ++i) out.sp.pivotCenter[i] = g_coreg.linkCenter[i];
    }
  };
  const bool isPetPair = g_coreg.linkActive && petOld && petNew;
  const int effSubMode = g_coreg.subtractModeUserSet
                             ? std::clamp(g_coreg.subtractMode, 0, 2)
                             : (isPetPair ? 0 : 1);
  out.sp.mode = static_cast<pet::SubtractMode>(effSubMode);
  out.sp.normalize = (effSubMode == 1);
  out.sp.slabCount = g_coreg.subtractSlab;
  out.sp.checkerOutOfOverlap = true;
  out.sp.revealEnabled = g_coreg.revealActive;
  out.sp.revealNormX = g_coreg.revealNormX;
  out.sp.revealNormY = g_coreg.revealNormY;
  out.sp.revealSizeFrac = g_coreg.revealSizeFrac;
  // Текущие окна A (fixed) и B (moving) для режима Windowed и «форточки».
  paneWindowLevel(g_coreg.fixedPane >= 0 ? g_coreg.fixedPane : 0,
                  out.sp.fixedWindowWidth, out.sp.fixedWindowLevel);
  paneWindowLevel(g_coreg.movingPane >= 0 ? g_coreg.movingPane : 1,
                  out.sp.movingWindowWidth, out.sp.movingWindowLevel);

  if (isPetPair) {
    // Pane0=Новое, Pane1=Старое. fixed=New, moving=Old → New−Old без flipSign.
    out.fixed = petNew;
    out.moving = petOld;
    out.params = g_coreg.linkParams;
    copyLinkPivot();
    out.sp.flipSign = false;
    mapSlice(*petNew);
  } else if (g_coreg.neighborReady && !g_coreg.aligned.empty() && !g_coreg.fixedGrid.empty() &&
             !g_coreg.manualDragging) {
    out.fixed = &g_coreg.fixedGrid;
    out.moving = g_coreg.movingGrid.empty() ? &g_state.fusionVolume : &g_coreg.movingGrid;
    out.params = {};
    out.aligned = &g_coreg.aligned;
    out.subSlice = std::clamp(refSlice, 0, std::max(out.fixed->depth - 1, 0));
  } else if (!g_coreg.fixedGrid.empty() && !g_coreg.movingGrid.empty()) {
    out.fixed = &g_coreg.fixedGrid;
    out.moving = &g_coreg.movingGrid;
    if (g_coreg.linkActive || g_coreg.manualDragging) {
      out.params = g_coreg.linkParams;
      copyLinkPivot();
    }
    mapSlice(*out.fixed);
  } else if (!g_state.fusionVolume.empty()) {
    // Фьюжн-вычитание без compare: CT geometry + PET voxels as moving — недостаточно
    // для fixed voxels; берём fixedGrid если есть, иначе ошибка.
    out.error = "нет объёма для вычитания (нужна корегистрация или два ПЭТ)";
    return out;
  } else {
    out.error = "нет объёма для вычитания";
    return out;
  }

  if (!out.fixed || out.fixed->empty() || !out.moving || out.moving->empty()) {
    out.error = "пустой объём вычитания";
    return out;
  }
  out.ok = true;
  return out;
}

bool buildFusionFrame(std::vector<std::uint8_t>& rgb, int& width, int& height,
                      std::string& error, bool petOnly = false) {
  if (g_state.series.color) {
    error = "фьюжн строится по HU, у цветного среза их нет";
    return false;
  }
  pet::FusionParams params = g_state.fusionParams;
  // «Карта» управляет раскраской ПЭТ-слоя и во фьюжне, и в 3D. Серая карта
  // (она же стоит по умолчанию для обычных срезов) для фьюжна не годится:
  // ПЭТ-слой в ней сливается с подложкой. Тогда берём hot iron — и в стеке,
  // и в MPR.
  params.map = g_state.map == pet::ColourMap::Gray ? pet::ColourMap::HotIron : g_state.map;

  // Sticky: g_coreg.subtract переживает per-pane swap fusionSubtract.
  const bool showSubtractHere =
      (g_coreg.subtractDisplayPane >= 0)
          ? (g_coreg.subtract && g_activeSeriesPane == g_coreg.subtractDisplayPane)
          : (g_state.fusionSubtract &&
             !(g_coreg.linkActive && g_activeSeriesPane >= 0 &&
               g_activeSeriesPane != g_coreg.fixedPane));

  if (g_state.viewMode >= 1 && g_state.viewMode <= 3) {
    if (!ensureVolume()) {
      error = g_state.error;
      return false;
    }
    if (g_state.mprCenterPending) {
      g_state.mprIndex = std::max(mprSliceCount() / 2, 0);
      g_state.mprCenterPending = false;
    }
    const MprAxes axes = mprAxes(g_state.viewMode);
    const int limit = axisSize(axes.fixedAxis);
    g_state.mprIndex = std::clamp(g_state.mprIndex, 0, std::max(limit - 1, 0));
    pet::VolumeGrid ct;
    pet::fillVolumeGeometry(g_state.series, g_state.volumeWidth, g_state.volumeHeight,
                            g_state.volumeDepth, ct);
    ct.spacingZ = sliceSpacingMm();
    pet::FusionPlane plane;
    plane.fixedAxis = axes.fixedAxis;
    plane.uAxis = axes.u.axis;
    plane.vAxis = axes.v.axis;
    plane.uFlip = axes.u.sign < 0;
    plane.vFlip = axes.vFlip;
    plane.sliceIndex = g_state.mprIndex;
    // t74: карта вычитания и в MPR (AX/COR/SAG) — те же объёмы, порог и палитра,
    // что в стеке; подложка строится из fixed по текущему окну.
    if (showSubtractHere && !petOnly) {
      SubtractSetup sc = prepareSubtract(ct, g_state.mprIndex);
      if (!sc.ok) {
        error = sc.error;
        return false;
      }
      sc.sp.underlayWidth = g_state.windowWidth;
      sc.sp.underlayLevel = g_state.windowLevel;
      if (!pet::makeSubtractionPlane(*sc.fixed, *sc.moving, plane, sc.params, rgb, error,
                                     sc.aligned, sc.sp)) {
        return false;
      }
      width = axisSize(axes.u.axis);
      height = axisSize(axes.v.axis);
      g_state.viewPixelWidth = axisSpacing(axes.u.axis);
      g_state.viewPixelHeight = axisSpacing(axes.v.axis);
      return true;
    }
    // Только ПЭТ: подложку гасим неподходящим окном — она становится чёрной,
    // а слой ПЭТ остаётся со своей раскраской.
    const float baseWidth = petOnly ? 1.0f : g_state.windowWidth;
    const float baseLevel = petOnly ? 1.0e6f : g_state.windowLevel;
    if (!pet::makeFusionPlane(g_state.volumeVoxels.data(), g_state.volumeVoxels.size(), ct,
                              g_state.fusionVolume, plane, params, baseWidth,
                              baseLevel, rgb, error, alignedPetFor(ct))) {
      return false;
    }
    width = axisSize(axes.u.axis);
    height = axisSize(axes.v.axis);
    g_state.viewPixelWidth = axisSpacing(axes.u.axis);
    g_state.viewPixelHeight = axisSpacing(axes.v.axis);
    return true;
  }

  const std::int16_t* data = nullptr;
  int sliceWidth = 0;
  int sliceHeight = 0;
  if (!sliceFor(g_state.sliceIndex, data, sliceWidth, sliceHeight, error) || !data) return false;
  const std::size_t count =
      static_cast<std::size_t>(sliceWidth) * static_cast<std::size_t>(sliceHeight);
  std::vector<std::uint8_t> gray(count);
  // Только ПЭТ: подложка чёрная, значение не должно попасть в окно.
  const float lower = petOnly ? 1.0e9f : g_state.windowLevel - g_state.windowWidth * 0.5f;
  const float scale = petOnly ? 0.0f : 255.0f / std::max(g_state.windowWidth, 1.0f);
  for (std::size_t i = 0; i < count; ++i) {
    float value = (static_cast<float>(data[i]) - lower) * scale;
    value = value < 0.0f ? 0.0f : (value > 255.0f ? 255.0f : value);
    gray[i] = static_cast<std::uint8_t>(value);
  }
  pet::VolumeGrid ct;
  pet::fillVolumeGeometry(g_state.series, sliceWidth, sliceHeight, g_state.sliceCount, ct);
  ct.spacingZ = sliceSpacingMm();
  if (showSubtractHere) {
    // Знаковое вычитание: нужны ВОКСЕЛИ fixed (fillVolumeGeometry их не даёт).
    // Предпочтительно ПЭТ−ПЭТ (Новое − Старое); иначе MR−MR.
    SubtractSetup sc = prepareSubtract(ct, g_state.sliceIndex);
    if (!sc.ok) {
      error = sc.error;
      return false;
    }
    sc.sp.underlayGray = gray.data();
    if (!pet::makeSubtractionSlice(*sc.fixed, *sc.moving, sc.subSlice, sc.params, rgb, error,
                                   sc.aligned, sc.sp)) {
      return false;
    }
    width = sc.fixed->width;
    height = sc.fixed->height;
    return true;
  }
  std::vector<std::uint8_t> rgba;
  if (!pet::makeFusionOverlay(ct, g_state.fusionVolume, g_state.sliceIndex, params,
                              rgba, error, alignedPetFor(ct))) {
    return false;
  }
  pet::blendFusion(gray, rgba, rgb);
  width = sliceWidth;
  height = sliceHeight;
  return true;
}

// Демо-объём, если настоящая серия ещё не открыта.
const std::vector<std::int16_t>& syntheticSlice(int index) {
  static std::vector<std::int16_t> buffer;
  pet::SliceRequest request;
  request.modality = pet::Modality::CT;
  request.plane = pet::Plane::Axial;
  request.index = index;
  buffer = pet::makeCtSlice(request);
  return buffer;
}

// 3D-проекция: максимальная интенсивность вдоль луча. Считается ядром на
// процессоре — на 384x384 это около секунды, а compute-шейдер добавим, когда
// будет на чём проверить.

// CPU fallback for PET inverted MIP (white bg, dark foci) when compute shader
// is unavailable (e.g. Wine without CS 5.0).

bool runningOnWine() {
#ifdef _WIN32
  static int cached = -1;
  if (cached < 0) {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    cached = (ntdll && GetProcAddress(ntdll, "wine_get_version")) ? 1 : 0;
  }
  return cached == 1;
#else
  return false;
#endif
}

bool buildInvertedMipFrame(std::vector<std::uint8_t>& rgb, int& width, int& height,
                           std::string& error) {
  if (!ensureVolume()) {
    error = g_state.error;
    return false;
  }
  pet::MipParams params;
  params.yawDegrees = g_state.mipYaw;
  params.pitchDegrees = g_state.mipPitch;
  params.zoom = g_state.mipZoom;
  params.width = std::clamp(g_state.volumeWidth, 64, 384);
  params.height = std::clamp(g_state.volumeHeight, 64, 384);
  params.windowWidth = g_state.windowWidth;
  params.windowLevel = g_state.windowLevel;
  const pet::DicomSeries& series = g_state.series;
  for (int i = 0; i < 3; ++i) {
    params.rowDirection[i] = series.rowDirection[i];
    params.columnDirection[i] = series.columnDirection[i];
    params.normalDirection[i] = series.normalDirection[i];
  }
  pet::VolumeGeometry geometry;
  geometry.width = g_state.volumeWidth;
  geometry.height = g_state.volumeHeight;
  geometry.depth = g_state.volumeDepth;
  geometry.spacingX = series.columnSpacing > 0.0 ? series.columnSpacing : 1.0;
  geometry.spacingY = series.pixelSpacing > 0.0 ? series.pixelSpacing : 1.0;
  geometry.spacingZ = sliceSpacingMm();
  std::vector<std::uint8_t> bytes;
  if (!pet::renderMip(g_state.volumeVoxels.data(), geometry, params, bytes, error)) return false;
  width = params.width;
  height = params.height;
  rgb.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3);
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    const std::uint8_t inv = static_cast<std::uint8_t>(255 - bytes[i]);
    rgb[i * 3] = rgb[i * 3 + 1] = rgb[i * 3 + 2] = inv;
  }
  return true;
}

bool buildMipFrame(std::int16_t*& data, int& width, int& height, std::string& error) {
  if (!ensureVolume()) {
    error = g_state.error;
    return false;
  }
  pet::MipParams params;
  params.yawDegrees = g_state.mipYaw;
  params.pitchDegrees = g_state.mipPitch;
  params.zoom = g_state.mipZoom;
  params.width = std::clamp(g_state.volumeWidth, 64, 384);
  params.height = std::clamp(g_state.volumeHeight, 64, 384);
  params.windowWidth = g_state.windowWidth;
  params.windowLevel = g_state.windowLevel;
  const pet::DicomSeries& series = g_state.series;
  for (int i = 0; i < 3; ++i) {
    params.rowDirection[i] = series.rowDirection[i];
    params.columnDirection[i] = series.columnDirection[i];
    params.normalDirection[i] = series.normalDirection[i];
  }
  pet::VolumeGeometry geometry;
  geometry.width = g_state.volumeWidth;
  geometry.height = g_state.volumeHeight;
  geometry.depth = g_state.volumeDepth;
  geometry.spacingX = series.columnSpacing > 0.0 ? series.columnSpacing : 1.0;
  geometry.spacingY = series.pixelSpacing > 0.0 ? series.pixelSpacing : 1.0;
  geometry.spacingZ = sliceSpacingMm();
  std::vector<std::uint8_t> bytes;
  if (!pet::renderMip(g_state.volumeVoxels.data(), geometry, params, bytes, error)) return false;
  g_state.mipCache.assign(bytes.begin(), bytes.end());
  data = g_state.mipCache.data();
  width = params.width;
  height = params.height;
  return true;
}

// Загрузка среза: сначала кэш, потом диск. Возвращает false, если файл не читается.
// --- Фоновая предзагрузка соседних срезов -------------------------------------
// Первый проход по серии декодировал каждый срез синхронно в UI-потоке.
// Один постоянный поток декодирует соседние срезы заранее и складывает их в
// очередь готовых; UI-поток переносит их в SliceCache в drainSlicePrefetch().
// Сам SliceCache трогает только UI-поток.
struct PrefetchSlice {
  int index = 0;
  std::string path;
  int frame = 0;
};

struct PrefetchResult {
  std::uint64_t generation = 0;
  std::string uid;
  int index = 0;
  std::string path;
  int frame = 0;
  std::vector<std::int16_t> pixels;
};

struct SlicePrefetcher {
  std::mutex mutex;
  std::condition_variable cv;
  std::thread worker;
  bool started = false;
  bool stop = false;
  std::uint64_t generation = 0;
  std::string uid;
  pet::DicomSeries series;          // копия метаданных для loadDicomSlice
  std::deque<PrefetchSlice> queue;
  std::vector<PrefetchResult> done;
};

SlicePrefetcher g_prefetch;

void slicePrefetchLoop() {
  for (;;) {
    PrefetchSlice item;
    pet::DicomSeries series;
    std::string uid;
    std::uint64_t generation = 0;
    {
      std::unique_lock<std::mutex> lock(g_prefetch.mutex);
      g_prefetch.cv.wait(lock, [] { return g_prefetch.stop || !g_prefetch.queue.empty(); });
      if (g_prefetch.stop) return;
      item = g_prefetch.queue.front();
      g_prefetch.queue.pop_front();
      series = g_prefetch.series;
      uid = g_prefetch.uid;
      generation = g_prefetch.generation;
    }
    // Диск и декодирование — без блокировки очереди.
    pet::DicomPixels pixels;
    std::string error;
    if (!pet::loadDicomSlice(item.path, series, pixels, error, item.frame) || pixels.color ||
        pixels.hu.empty()) {
      continue;
    }
    std::lock_guard<std::mutex> lock(g_prefetch.mutex);
    if (generation != g_prefetch.generation) continue;
    PrefetchResult result;
    result.generation = generation;
    result.uid = uid;
    result.index = item.index;
    result.path = item.path;
    result.frame = item.frame;
    result.pixels = std::move(pixels.hu);
    g_prefetch.done.push_back(std::move(result));
  }
}

void stopSlicePrefetch() {
  {
    std::lock_guard<std::mutex> lock(g_prefetch.mutex);
    if (!g_prefetch.started) return;
    g_prefetch.stop = true;
  }
  g_prefetch.cv.notify_all();
  if (g_prefetch.worker.joinable()) g_prefetch.worker.join();
}

void drainSlicePrefetch() {
  std::vector<PrefetchResult> done;
  {
    std::lock_guard<std::mutex> lock(g_prefetch.mutex);
    if (g_prefetch.done.empty()) return;
    done.swap(g_prefetch.done);
  }
  if (g_state.synthetic || g_state.memoryVolume || g_state.series.color) return;
  for (PrefetchResult& result : done) {
    if (result.uid != g_state.series.seriesInstanceUid) continue;
    if (result.index < 0 || result.index >= static_cast<int>(g_state.series.slices.size())) continue;
    const pet::DicomSlice& slice = g_state.series.slices[static_cast<std::size_t>(result.index)];
    if (slice.path != result.path || slice.frame != result.frame) continue;
    if (g_state.cache.get(result.index)) continue;
    g_state.cache.put(result.index, std::move(result.pixels));
  }
}

int g_prefetchLastIndex = -1;
const void* g_prefetchLastSeries = nullptr;

void requestSlicePrefetch(int index) {
  if (g_state.synthetic || g_state.memoryVolume || g_state.series.color) return;
  const int count = static_cast<int>(g_state.series.slices.size());
  if (count <= 1 || index < 0 || index >= count) return;
  const void* seriesKey = static_cast<const void*>(g_state.series.slices.data());
  int direction = 1;
  if (g_prefetchLastSeries == seriesKey && g_prefetchLastIndex >= 0 && index < g_prefetchLastIndex) {
    direction = -1;
  }
  g_prefetchLastIndex = index;
  g_prefetchLastSeries = seriesKey;

  std::vector<int> wanted;
  for (int step = 1; step <= 8; ++step) {
    const int next = index + direction * step;
    if (next >= 0 && next < count) wanted.push_back(next);
  }
  for (int step = 1; step <= 4; ++step) {
    const int next = index - direction * step;
    if (next >= 0 && next < count) wanted.push_back(next);
  }

  {
    std::lock_guard<std::mutex> lock(g_prefetch.mutex);
    if (g_prefetch.stop) return;
    const bool seriesChanged =
        g_prefetch.uid != g_state.series.seriesInstanceUid ||
        g_prefetch.series.slices.size() != g_state.series.slices.size();
    if (seriesChanged) {
      ++g_prefetch.generation;
      g_prefetch.uid = g_state.series.seriesInstanceUid;
      g_prefetch.series = g_state.series;
      g_prefetch.done.clear();
    }
    // Очередь заменяем целиком: старые заявки при дальнем прыжке не нужны.
    g_prefetch.queue.clear();
    for (int next : wanted) {
      if (g_state.cache.pixels.count(next) != 0) continue;
      const pet::DicomSlice& slice = g_state.series.slices[static_cast<std::size_t>(next)];
      if (slice.path.empty()) continue;
      g_prefetch.queue.push_back(PrefetchSlice{next, slice.path, slice.frame});
    }
    if (!g_prefetch.started) {
      g_prefetch.started = true;
      g_prefetch.worker = std::thread(slicePrefetchLoop);
    }
  }
  g_prefetch.cv.notify_one();
}


bool sliceFor(int index, const std::int16_t*& data, int& width, int& height, std::string& error) {
  // Совмещённая двигаемая серия в сетке фиксированной (соседнее окно).
  if (g_coreg.neighborReady && !g_coreg.aligned.empty() &&
      g_activeSeriesPane == g_coreg.movingPane) {
    if (index < 0 || index >= g_coreg.aligned.depth) {
      error.clear();
      return false;
    }
    const std::size_t plane = static_cast<std::size_t>(g_coreg.aligned.width) *
                              static_cast<std::size_t>(g_coreg.aligned.height);
    const std::size_t base = static_cast<std::size_t>(index) * plane;
    g_coregSliceBuf.resize(plane);
    for (std::size_t i = 0; i < plane; ++i) {
      g_coregSliceBuf[i] = static_cast<std::int16_t>(
          std::clamp(std::lround(static_cast<double>(g_coreg.aligned.values[base + i])),
                     -32768L, 32767L));
    }
    data = g_coregSliceBuf.data();
    width = g_coreg.aligned.width;
    height = g_coreg.aligned.height;
    return true;
  }
  if (g_state.synthetic || g_state.series.slices.empty()) {
    const std::vector<std::int16_t>& slice = syntheticSlice(index);
    if (slice.empty()) {
      error = "core returned no pixels for the requested slice";
      return false;
    }
    data = slice.data();
    width = g_state.series.width > 0 ? g_state.series.width : 512;
    height = g_state.series.height > 0 ? g_state.series.height : 512;
    return true;
  }

  if (index < 0 || index >= static_cast<int>(g_state.series.slices.size())) {
    error.clear();
    return false;
  }
  // NIfTI / другой memory-объём: срезы лежат в volumeVoxels, файлов DICOM нет.
  if (g_state.memoryVolume && !g_state.volumeVoxels.empty() &&
      g_state.series.width > 0 && g_state.series.height > 0) {
    const int w = g_state.series.width;
    const int h = g_state.series.height;
    const std::size_t plane = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    const std::size_t base = plane * static_cast<std::size_t>(index);
    if (base + plane > g_state.volumeVoxels.size()) {
      error = "срез NIfTI вне объёма";
      return false;
    }
    static thread_local std::vector<std::int16_t> niftiSliceBuf;
    niftiSliceBuf.assign(g_state.volumeVoxels.begin() + static_cast<std::ptrdiff_t>(base),
                         g_state.volumeVoxels.begin() + static_cast<std::ptrdiff_t>(base + plane));
    data = niftiSliceBuf.data();
    width = w;
    height = h;
    return true;
  }
  drainSlicePrefetch();
  // Объём уже собран в памяти (MPR, измерения, VOI): берём срез оттуда, а не
  // читаем файл заново после вытеснения из кэша. Порядок и значения те же,
  // что у sliceFor: ensureCpuVolume()/ensureVolume() кладут срез index
  // в плоскость index без преобразований.
  if (!g_state.memoryVolume && g_state.series.width > 0 && g_state.series.height > 0 &&
      g_state.volumeWidth == g_state.series.width && g_state.volumeHeight == g_state.series.height &&
      g_state.volumeDepth == static_cast<int>(g_state.series.slices.size()) &&
      g_state.volumeVoxels.size() == static_cast<std::size_t>(g_state.series.width) *
                                        static_cast<std::size_t>(g_state.series.height) *
                                        g_state.series.slices.size()) {
    const std::size_t plane = static_cast<std::size_t>(g_state.series.width) *
                              static_cast<std::size_t>(g_state.series.height);
    data = g_state.volumeVoxels.data() + plane * static_cast<std::size_t>(index);
    width = g_state.series.width;
    height = g_state.series.height;
    return true;
  }
  const pet::DicomSlice& slice = g_state.series.slices[static_cast<std::size_t>(index)];
  if (const std::vector<std::int16_t>* cached = g_state.cache.get(index)) {
    data = cached->data();
    width = g_state.series.width;
    height = g_state.series.height;
    return true;
  }
  pet::DicomPixels pixels;
  if (!pet::loadDicomSlice(slice.path, g_state.series, pixels, error, slice.frame)) return false;
  if (pixels.width <= 0 || pixels.height <= 0) {
    error = "empty slice " + slice.path;
    return false;
  }
  g_state.series.width = pixels.width;
  g_state.series.height = pixels.height;
  g_state.cache.put(index, std::move(pixels.hu));
  const std::vector<std::int16_t>* cached = g_state.cache.get(index);
  if (!cached) {
    error = "slice cache rejected slice";
    return false;
  }
  data = cached->data();
  width = g_state.series.width;
  height = g_state.series.height;
  return true;
}

// Пиксели нескольких срезов подряд: окно по одному срезу врёт, если он
// попал на край стека или на пустой кадр.
bool collectSamplePixels(std::vector<std::int16_t>& sample) {
  sample.clear();
  if (g_state.synthetic || g_state.series.slices.empty() || g_state.sliceCount <= 0) return false;
  const int step = std::max(1, g_state.sliceCount / 8);
  for (int index = 0; index < g_state.sliceCount; index += step) {
    const std::int16_t* data = nullptr;
    int width = 0;
    int height = 0;
    std::string error;
    if (!sliceFor(index, data, width, height, error) || !data) continue;
    const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    sample.insert(sample.end(), data, data + count);
  }
  return !sample.empty();
}

// Окно по перцентилям: включается, когда тег Window/Level не подходит данным.
bool isCoregTabActive();

bool applyAutoWindow() {
  if (isCoregTabActive() && g_coreg.subtract && g_coreg.subtractDisplayPane >= 0 &&
      g_activePane == g_coreg.subtractDisplayPane) {
    // t73u: сброс окна на карте вычитания — авто-шкала Δ и порог 20%.
    g_coreg.subtractRange = 1.0;
    g_coreg.subtractThreshold = 0.20;
    wchar_t buf[128];
    swprintf(buf, 128, L"● Вычитание · порог %d%%",
             static_cast<int>(std::lround(g_coreg.subtractThreshold * 100.0)));
    g_coreg.status = buf;
    ++g_frameEpoch;
    g_state.sliceDirty = true;
    return true;
  }
  std::vector<std::int16_t> sample;
  if (!collectSamplePixels(sample)) return false;
  const pet::AutoWindow window = pet::computeAutoWindow(sample.data(), sample.size());
  if (!window.valid) return false;
  g_state.windowWidth = std::max(window.width(), 10.0f);
  g_state.windowLevel = window.level();
  g_state.windowAuto = true;
  return true;
}

void setWindowLevelFromSeries() {
  g_state.windowAuto = false;
  if (g_state.synthetic) {
    g_state.windowWidth = 400.0f;
    g_state.windowLevel = 40.0f;
    return;
  }
  const pet::DicomSeries& series = g_state.series;
  if (series.windowWidth > 1.0) {
    g_state.windowWidth = static_cast<float>(series.windowWidth);
    g_state.windowLevel = static_cast<float>(series.windowCenter);

    // Тег Window/Level бывает выставлен для другой шкалы (например, для
    // сохранённых значений без rescale). Если данные в него не попадают,
    // экран остаётся чёрным — тогда окно считается по перцентилям.
    std::vector<std::int16_t> sample;
    if (collectSamplePixels(sample)) {
      const pet::SliceStats stats = pet::computeSliceStats(sample.data(), 1,
                                                           static_cast<int>(sample.size()));
      const float lower = g_state.windowLevel - 0.5f * g_state.windowWidth;
      const float upper = g_state.windowLevel + 0.5f * g_state.windowWidth;
      if (static_cast<float>(stats.p99) < lower || static_cast<float>(stats.p1) > upper) {
        applyAutoWindow();
      }
    }
    return;
  }
  // В файле окна нет: считаем по данным.
  if (applyAutoWindow()) return;
  g_state.windowWidth = series.modality == "PT" ? 20000.0f : 400.0f;
  g_state.windowLevel = series.modality == "PT" ? 10000.0f : 40.0f;
}

enum MeasureTool { kToolNone = 0, kToolRuler, kToolRoi, kToolVoi, kToolThresholdVoi,
                    kToolPan, kToolZoom, kToolCursor3d,
                    kToolArea, kToolAngle, kToolArrow, kToolPencil, kToolCount };
MeasureTool g_tool = kToolNone;
bool g_angleDraftActive = false;
struct Annotation {
  int pane = 0;
  int tool = kToolNone;
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // относительно левого верха панели
  // 2D-измерение (линейка, ROI) хранит ещё и пиксели среза: при зуме и сдвиге
  // панели фигура пересчитывается в экран, поэтому масштабируется вместе с
  // картинкой и остаётся на той же анатомии. x0..y1 — последние экранные
  // координаты (черновик, правка, подписи).
  bool hasPlane = false;
  double planeX0 = 0.0, planeY0 = 0.0, planeX1 = 0.0, planeY1 = 0.0;
  // Точки контура/штриха/угла: screenPoints (черновик) и planePoints (пиксели среза).
  std::vector<pet::Point2D> screenPoints;
  std::vector<pet::Point2D> planePoints;
  // Прямоугольник вместо эллипса (Shift при протяжке): для ROI — площадь
  // прямоугольником, для VOI — коробка, а не сфера. Клиницисту нужны обе
  // формы: орган удобнее обвести прямоугольником, очаг — эллипсом.
  bool rect = false;
  // Геометрия VOI в мм LPS: по ней контур строится на всех плоскостях и во
  // всех панелях, а не только там, где протянули мышью.
  bool hasVolume = false;
  double centreMm[3] = {0.0, 0.0, 0.0};
  double sizeMm[3] = {0.0, 0.0, 0.0};   // диаметр сферы или размеры коробки
  std::wstring text;
  // 2D-измерение принадлежит конкретному срезу: при листании оно не должно
  // висеть поверх чужих кадров с неверными координатами.
  int sliceMode = -1;
  int sliceIndex = -1;
  bool selected = false;
  // Распределение значений в области и подпись, по какой шкале оно построено.
  pet::ValueHistogram histogram;
  std::wstring histogramTitle;
  // Сырые значения области: цифры на экране строятся из них при каждой
  // перерисовке, поэтому переключение SUVbw/SUVlbm/сырые меняет все
  // измерения сразу, а не только пороговый VOI.
  pet::MeasurementStats stats;
  int statsKind = 0;        // 0 — нет, 1 — ПЭТ, 2 — КТ/МР в единицах изображения
  int statsExtent = 0;      // 0 — нет, 1 — площадь мм², 2 — объём см³
  double peakRaw = 0.0;     // SUVpeak в единицах слоя: пересчитывается в SUV
                            // при смене шкалы, иначе цифра врёт после U
  // Какой пороговый VOI описывает эта подпись. Несколько пороговых VOI
  // живут одновременно, и правка одного не должна переписывать чужие цифры.
  int thresholdId = 0;
};

extern int g_selectedAnnotation;
std::vector<Annotation> g_annotations;

// Один активный пороговый VOI: сама 3D-маска не хранится, только контуры её
// проекций и сетка, по которой считали. Так большие КТ-объёмы не копируются
// в память ради отрисовки.
struct ThresholdState {
  bool valid = false;
  bool usePet = false;          // слой, по которому считали: менять его при [/] нельзя
  int mode = 0;                 // 0 — % от максимума, 1 — SUVbw, 2 — SUVlbm
  int percent = 40;
  double absoluteSuv = 2.0;
  double threshold = 0.0;       // в единицах слоя
  std::size_t voxels = 0;
  double mean = 0.0, max = 0.0, volumeCm3 = 0.0, boxVolumeCm3 = 0.0;
  pet::VolumeGrid grid;         // только геометрия, без копии объёма
  pet::VoiBox box;              // рамка в индексах этой сетки
  // Рамка в мм вдоль осей сетки слоя, от её origin. Это единственный источник
  // истины: индексы маски, рисунок и цифры выводятся из неё. Раньше размер
  // считался по одной сетке, а рисовался по другой — рамка и маска разъезжались.
  double loAxis[3] = {0.0, 0.0, 0.0};
  double hiAxis[3] = {0.0, 0.0, 0.0};
  double centreMm[3] = {0.0, 0.0, 0.0};
  double sizeMm[3] = {0.0, 0.0, 0.0};
  std::vector<std::uint8_t> mask;         // маска только внутри box
  pet::ContourPlane contours[3];          // проекции (для отчётов)
  // Воксель с максимумом в сетке порога (для маркера и прыжка курсора).
  int maxIjk[3] = {0, 0, 0};
  double maxMm[3] = {0.0, 0.0, 0.0};
  bool hasMax = false;
  int id = 0;
  // UID серии, из которой взяты воксели порога (фьюжн-ПЭТ или основа).
  // g_state описывает только активную панель, а куб правят в любом окне,
  // поэтому объём ищется по этому UID во всех панелях.
  std::string sourceUid;
};
// Несколько пороговых VOI. g_threshold — активный: его правят ручки,
// клавиши порога и кнопки режима. Остальные хранятся рядом и рисуются тоже.
std::vector<ThresholdState> g_thresholdBank;
int g_thresholdActive = -1;
int g_thresholdNextId = 1;
ThresholdState g_thresholdFallback;

ThresholdState& thresholdActive() {
  if (g_thresholdActive >= 0 &&
      g_thresholdActive < static_cast<int>(g_thresholdBank.size())) {
    return g_thresholdBank[static_cast<std::size_t>(g_thresholdActive)];
  }
  return g_thresholdFallback;
}
#define g_threshold thresholdActive()

bool anyThresholdValid() {
  for (const ThresholdState& item : g_thresholdBank) {
    if (item.valid) return true;
  }
  return g_thresholdFallback.valid;
}

void clearThresholdBank() {
  g_thresholdBank.clear();
  g_thresholdActive = -1;
  g_thresholdFallback = ThresholdState{};
}

void dropThresholdId(int id) {
  if (id == 0) return;
  for (std::size_t i = 0; i < g_thresholdBank.size(); ++i) {
    if (g_thresholdBank[i].id != id) continue;
    g_thresholdBank.erase(g_thresholdBank.begin() + static_cast<std::ptrdiff_t>(i));
    if (g_thresholdActive == static_cast<int>(i)) {
      g_thresholdActive = g_thresholdBank.empty() ? -1 : static_cast<int>(g_thresholdBank.size()) - 1;
    } else if (g_thresholdActive > static_cast<int>(i)) {
      --g_thresholdActive;
    }
    return;
  }
}

void activateThresholdId(int id) {
  for (std::size_t i = 0; i < g_thresholdBank.size(); ++i) {
    if (g_thresholdBank[i].id == id) {
      g_thresholdActive = static_cast<int>(i);
      return;
    }
  }
}

// Хлебные крошки: кольцевой список последних шагов. Без них crash-файл
// говорил только «где-то упало», а жалоба «вылетает, когда тяну VOI на
// сагиттале» требовала угадывать место. Крошки пишутся в crash-файл вместе
// с обратным стеком (адреса модуль-относительные, по ним видно функцию).
constexpr int kBreadcrumbCount = 40;
const char* g_breadcrumbs[kBreadcrumbCount] = {};
unsigned g_breadcrumbAt = 0;

void crumb(const char* text) {
  g_breadcrumbs[g_breadcrumbAt % kBreadcrumbCount] = text;
  ++g_breadcrumbAt;
}

double axisMmOfPoint(const pet::VolumeGrid& grid, const double mm[3], int axis);
void adjustThreshold(int deltaPercent);
void jumpThresholdToMax();
void cycleThresholdMode();
void setThresholdMode(int mode);
void setSuvMode(int mode);
void refreshAllAnnotationTexts();
std::wstring fmtNumber(double value, int digits);
void updateThresholdAnnotation(const std::wstring& text,
                               const pet::ValueHistogram& histogram,
                               const std::wstring& title);
bool rebuildThresholdVoi(const pet::VoiBox& box, const pet::VolumeGrid& geometry,
                         bool usePet, const std::int16_t* voxels, std::size_t count,
                         std::wstring& text, pet::ValueHistogram* outHistogram = nullptr,
                         std::wstring* outTitle = nullptr, bool withContours = true,
                         const int* seedIjk = nullptr);
void syncThresholdGeometry();
Annotation g_draft;
bool g_toolDragging = false;

// Перетаскивание куба порогового VOI. Рамка живёт в мм вдоль осей сетки слоя:
// углы меняют две оси, середины граней — одну, внутри куб переносится целиком.
struct ThresholdHandleDrag {
  bool active = false;
  bool move = false;
  int pane = 0;
  int handle = -1;
  int thresholdId = 0;   // какой VOI тянем: g_thresholdActive во время paint скачет
  double startAxis[3] = {0, 0, 0};
  double loAxis[3] = {0, 0, 0};
  double hiAxis[3] = {0, 0, 0};
  double startMm[3] = {0, 0, 0};
  int uAxis = 0, vAxis = 1;
  bool uLow = false, uHigh = false, vLow = false, vHigh = false;
  pet::VolumeGrid grid;
  bool usePet = false;
  ULONGLONG lastRefresh = 0;
};
ThresholdHandleDrag g_handle;
bool placeThresholdCube(int pane, int x, int y);
bool startThresholdHandle(int pane, int x, int y);
void dragThresholdHandle(int x, int y);
void finishThresholdHandle();

bool openSeries(const std::wstring& path, bool quiet, pet::ScanProgress progress,
                const std::string& preferredUid, const std::vector<std::string>* files,
                bool keepLayout) {
  const std::string utf8 = narrow(path);
  pet::DicomSeries series;
  std::string error;
  if (!pet::scanDicom(utf8, series, error, std::move(progress), preferredUid, files)) {
    if (!quiet) {
      const std::wstring text = L"Не удалось открыть:\n" + path + L"\n\n" + widen(error);
      showWarning(g_state.window, narrow(text), L"Aegleum");
    }
    g_state.error = error;
    return false;
  }

  // Сначала снимаем старые панели (clearPaneSeries меняет g_state.series
  // местами со слотом панели), и только потом кладём новую серию: иначе
  // вместо новой открывалась старая серия активного слота — то самое
  // «первое исследование» после скачивания из ПАКС поверх текущего.
  const bool preserveLayout = keepLayout;
  if (!preserveLayout) resetViewForNewStudy();
  g_state.series = std::move(series);
  g_state.synthetic = false;
  g_state.memoryVolume = false;
  // Объём и его размеры от прежней серии (NIfTI) не должны переезжать на
  // DICOM: geomForPane брал volumeWidth/Height NIfTI, и КТ/МРТ вытягивалась
  // по чужому соотношению сторон.
  g_state.volumeVoxels.clear();
  g_state.volumeWidth = 0;
  g_state.volumeHeight = 0;
  g_state.volumeDepth = 0;
  g_niftiSource = pet::NiftiVolume{};
  g_niftiSourcePath.clear();
  g_niftiFrame = 0;
  g_state.cache.clear();
  g_state.fusionLoaded = false;
  g_state.fusionVisible = false;
  g_state.fusionDisplay = false;
  ++g_frameEpoch;
  g_state.fusionVolume = pet::VolumeGrid{};
  g_state.fusionSeries = pet::DicomSeries{};
  g_state.suv = pet::SuvCalibration{};
  g_state.suvLbm = pet::SuvCalibration{};
  g_annotations.clear();
  clearThresholdBank();
  g_handle = ThresholdHandleDrag{};
  // Открытие другой серии внутри исследования не должно схлопывать сетку
  // окон: раньше любой перенос серии в кадр сбрасывал раскладку до 1x1.
  g_state.suvMode = kSuvBw;
  g_state.suvPeak = 0.0;
  // Старый объём относится к прежней серии: его нельзя переиспользовать.
  if (!preserveLayout) {
    g_state.viewMode = 0;
    g_state.mprIndex = 0;
  }
  g_state.mprCenterPending = true;
  releaseVolumeTextures(g_state);
  g_state.sliceCount = static_cast<int>(g_state.series.slices.size());
  g_state.sliceIndex = preserveLayout ? g_state.sliceCount / 2 : 0;
  if (preserveLayout) preparePanesForSeries();
  g_state.sliceWidth = 0;
  g_state.sliceHeight = 0;
  g_state.sliceDirty = true;
  setWindowLevelFromSeries();

  std::wstring title = widen(g_state.series.description);
  if (title.empty()) title = widen(g_state.series.modality.empty() ? "DICOM" : g_state.series.modality);
  g_state.title = title;
  g_seriesPanel.root = narrow(seriesRoot(path));
  g_seriesPanel.fusion = -1;
  if (!quiet) refreshSeriesList(path, false);
  else g_seriesPanel.selected = seriesPanelIndex(g_state.series.seriesInstanceUid);
  return true;
}

void loadDemo() {
  g_state.synthetic = true;
  g_state.memoryVolume = false;
  g_state.series = pet::DicomSeries{};
  g_state.series.width = 512;
  g_state.series.height = 512;
  g_state.cache.clear();
  g_state.sliceCount = pet::sliceCount(pet::Plane::Axial);
  g_state.sliceIndex = g_state.sliceCount / 2;
  g_state.sliceDirty = true;
  g_state.windowWidth = 400.0f;
  g_state.windowLevel = 40.0f;
  g_state.windowAuto = false;
  g_state.title = L"demo volume";
}

std::wstring openDialog(HWND window) {
  wchar_t file[32768] = {0};
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = window;
  dialog.lpstrFile = file;
  dialog.nMaxFile = 32768;
  dialog.lpstrFilter = L"DICOM (*.dcm;*.ima)\0*.dcm;*.ima\0Все файлы\0*.*\0";
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  dialog.lpstrTitle = L"Открыть файл серии DICOM";
  if (!GetOpenFileNameW(&dialog)) return {};
  return std::wstring(file);
}

std::wstring openModuleArchiveDialog(HWND window) {
  wchar_t file[32768] = {0};
  OPENFILENAMEW dialog{};
  dialog.lStructSize = sizeof(dialog);
  dialog.hwndOwner = window;
  dialog.lpstrFile = file;
  dialog.nMaxFile = 32768;
  dialog.lpstrFilter = L"Модуль (*.zip;module.txt)\0*.zip;module.txt\0ZIP (*.zip)\0*.zip\0Все файлы\0*.*\0";
  dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  dialog.lpstrTitle = L"Установить модуль (ZIP или module.txt)";
  if (!GetOpenFileNameW(&dialog)) return {};
  return std::wstring(file);
}

bool emptyViewport();  // пустое окно без открытого исследования (определена ниже)
void updateTitle(HWND window, double fps) {
  // Форматирование без printf-семейства: у MSVC и MinGW разные сигнатуры.
  const int whole = static_cast<int>(fps);
  const int tenth = static_cast<int>((fps - static_cast<double>(whole)) * 10.0);
  std::wstring text = L"Aegleum 1.4.0";
  if (emptyViewport()) {
    SetWindowTextW(window, text.c_str());
    return;
  }
  if (!g_state.title.empty()) {
    text += L" \u00b7 ";
    text += g_state.title;
  }
  text += L" \u00b7 ";
  text += std::to_wstring(g_state.series.width);
  text += L"\u00d7";
  text += std::to_wstring(g_state.series.height);
  if (g_state.viewMode >= 1 && g_state.viewMode <= 3) {
    text += L" \u00b7 MPR ";
    text += g_state.viewMode == 1 ? L"axial " : (g_state.viewMode == 2 ? L"coronal " : L"sagittal ");
    text += std::to_wstring(g_state.mprIndex + 1);
    text += L"/";
    text += std::to_wstring(mprSliceCount());
  } else if (g_state.mipMode) {
    text += g_state.viewMode == 5 ? L" \u00b7 VR" : L" \u00b7 MIP";
    text += g_state.traceDisplay ? L" GPU" : L" CPU";
    text += L" \u00b7 ";
    text += std::to_wstring(static_cast<int>(g_state.mipYaw));
    text += L"\u00b0/";
    text += std::to_wstring(static_cast<int>(g_state.mipPitch));
    text += L"\u00b0";
  } else {
    text += L" \u00b7 slice ";
    text += std::to_wstring(g_state.sliceIndex + 1);
    text += L"/";
    text += std::to_wstring(g_state.sliceCount);
  }
  if (g_state.fusionVisible) text += L" \u00b7 PET";
  text += L" \u00b7 W ";
  text += std::to_wstring(static_cast<int>(g_state.windowWidth));
  text += L" L ";
  text += std::to_wstring(static_cast<int>(g_state.windowLevel));
  if (g_state.windowAuto) text += L" auto";
  if (g_state.sliceMax > g_state.sliceMin) {
    text += L" \u00b7 [";
    text += std::to_wstring(g_state.sliceMin);
    text += L"..";
    text += std::to_wstring(g_state.sliceMax);
    text += L"]";
  }
  text += L" \u00b7 ";
  text += std::to_wstring(whole);
  text += L".";
  text += std::to_wstring(tenth < 0 ? 0 : tenth);
  text += L" fps";
  SetWindowTextW(window, text.c_str());
}

// --- Панель инструментов ---------------------------------------------------
// Панель рисуется GDI в DIB-секцию, кадр загружается в текстуру и выводится
// полосой сверху. Текст остаётся системным шрифтом (без встроенных битмап-
// шрифтов), панель одинаково работает на настоящей видеокарте и под wine, и
// не мерцает, потому что рисуется в том же кадре, что и изображение.

constexpr int kPanelHeight = 56;
int contentTopY();  // toolbar + optional tab strip + module chrome
bool seriesPanelEffectiveVisible();
// kMaxPanes объявлен выше

// Несколько видов в одном окне: у каждой панели свой режим и свой срез, а
// окно/уровень, карта и фьюжн общие (связанные окна, как в клинических
// вьюерах). Глобальные поля AppState в любой момент описывают активную панель:
// обработчики мыши и клавиш меняют их, а render раскладывает по панелям.
struct SeriesPanel;  // объявлена ниже, нужна paneRect

extern SeriesPanel g_seriesPanel;

struct Pane {
  int viewMode = 0;
  bool mipMode = false;
  int sliceIndex = 0;
  int mprIndex = 0;
  // Сдвиг и зум — у каждой панели свои: в RadiAnt pan/zoom одного окна не
  // тащит за собой остальные. Синхронизация — только при включённой связи.
  float panX = 0.0f;
  float panY = 0.0f;
  float zoom = 1.0f;
  // Что показывать: -1 авто (основа + ПЭТ), 0 только основа, 1 только ПЭТ,
  // 2 пусто (окно ждёт перетащенную серию).
  int layer = -1;
  // Серию положили вместо фьюжна: это окно рисуется серым, пока пользователь
  // сам не включит карту. Иначе hot iron от наложения остаётся на МРТ.
  bool ignoreFusionMap = false;
  // t87u: цветовая карта (палитра) — своя у каждого окна, не утекает в соседние.
  pet::ColourMap map = pet::ColourMap::Gray;
  // t88u: «Негатив» (F11) — свой у каждого окна.
  bool invert = false;
  // 1.1.8: поворот и отражение — свои у каждого окна (как в RadiAnt).
  int rotQuarter = 0;  // 0: 0°, 1: 90° CW, 2: 180°, 3: 90° CCW
  bool flipH = false;
  bool flipV = false;
};
Pane g_panes[kMaxPanes];


// Своя серия у каждого окна. Раньше серия была одна на всё приложение,
// поэтому перетаскивание строки из списка серий в конкретный кадр меняло
// изображение во всех окнах сразу (preparePanesForSeries сбрасывала их все).
// Текстуры и объём MPR тоже общие, поэтому при переключении панели меняем
// местами состояние g_state и состояние панели, а не копируем большие буферы.
struct PaneSeries {
  bool loaded = false;
  std::string uid;
  pet::DicomSeries series;
  int sliceCount = 0;
  std::vector<std::int16_t> volumeVoxels;
  int volumeWidth = 0, volumeHeight = 0, volumeDepth = 0;
  bool memoryVolume = false;
  pet::NiftiVolume niftiSource;
  std::string niftiSourcePath;
  int niftiFrame = 0;
#ifdef _WIN32
  ID3D11Texture3D* volumeTexture = nullptr;
  ID3D11ShaderResourceView* volumeView = nullptr;
#else
  GLuint volumeTexture = 0;
#endif
  float windowWidth = 0.0f, windowLevel = 0.0f;
  bool windowAuto = false;
  std::wstring title;
  SliceCache cache;
};
PaneSeries g_paneSeries[kMaxPanes];
void paneWindowLevel(int pane, double& w, double& l) {
  const bool ownSlot = pane >= 0 && pane < kMaxPanes && g_paneSeries[pane].loaded &&
                       g_activeSeriesPane != pane;
  if (ownSlot && g_paneSeries[pane].windowWidth > 1.0f) {
    w = g_paneSeries[pane].windowWidth;
    l = g_paneSeries[pane].windowLevel;
  } else if (g_activeSeriesPane < 0 || g_activeSeriesPane == pane) {
    w = g_state.windowWidth;
    l = g_state.windowLevel;
  } else if (g_activeSeriesPane >= 0 && g_activeSeriesPane < kMaxPanes &&
             g_paneSeries[g_activeSeriesPane].windowWidth > 1.0f) {
    w = g_paneSeries[g_activeSeriesPane].windowWidth;
    l = g_paneSeries[g_activeSeriesPane].windowLevel;
  } else {
    w = g_state.windowWidth;
    l = g_state.windowLevel;
  }
}
int g_activeSeriesPane = -1;   // чья серия сейчас лежит в g_state (-1 — общая)

// Фьюжн (слой ПЭТ) тоже свой у каждого окна: у панели может быть свой ПЭТ со
// своими параметрами корегистрации, и второй фьюжн не затирает первый.
// Как и с серией, состояние активной панели лежит в g_state, остальных — в
// слотах; при переключении панели они меняются местами.
struct PaneFusion {
  bool loaded = false;
  bool visible = false;
  bool subtract = false;
  pet::DicomSeries series;
  pet::VolumeGrid volume;
  pet::FusionParams params;
  pet::SuvCalibration suv;
  pet::SuvCalibration suvLbm;
  int suvMode = kSuvBw;
  double suvPeak = 0.0;
};
PaneFusion g_paneFusion[kMaxPanes];

void swapPaneFusion(int pane) {
  if (pane < 0 || pane >= kMaxPanes) return;
  PaneFusion& slot = g_paneFusion[pane];
  std::swap(g_state.fusionLoaded, slot.loaded);
  std::swap(g_state.fusionVisible, slot.visible);
  std::swap(g_state.fusionSubtract, slot.subtract);
  std::swap(g_state.fusionSeries, slot.series);
  std::swap(g_state.fusionVolume, slot.volume);
  std::swap(g_state.fusionParams, slot.params);
  std::swap(g_state.suv, slot.suv);
  std::swap(g_state.suvLbm, slot.suvLbm);
  std::swap(g_state.suvMode, slot.suvMode);
  std::swap(g_state.suvPeak, slot.suvPeak);
}

// Воксели порогового VOI. g_state описывает только активную панель, а куб
// виден и правится во всех. При протяжке ручки в соседнем окне (ПЭТ-сагиттал
// рядом с фьюжном) g_state.fusionVolume оказывался пуст — пересчёт порога
// не находил объём и помечал VOI недействительным, куб исчезал. Ищем объём
// по UID серии-источника: активная панель лежит в g_state, остальные — в слотах.
struct ThresholdVoxels {
  const std::int16_t* data = nullptr;
  std::size_t count = 0;
};

ThresholdVoxels thresholdSourceVoxels(const ThresholdState& state) {
  const pet::VolumeGrid& grid = state.grid;
  if (grid.width <= 0 || grid.height <= 0 || grid.depth <= 0) return {};
  const std::size_t need = static_cast<std::size_t>(grid.width) *
                           static_cast<std::size_t>(grid.height) *
                           static_cast<std::size_t>(grid.depth);
  auto take = [&](const std::vector<std::int16_t>& voxels,
                  const std::string& uid) -> ThresholdVoxels {
    if (voxels.size() != need) return {};
    if (!state.sourceUid.empty() && !uid.empty() && uid != state.sourceUid) return {};
    return ThresholdVoxels{voxels.data(), voxels.size()};
  };
  if (state.usePet) {
    if (g_state.fusionLoaded) {
      const ThresholdVoxels hit =
          take(g_state.fusionVolume.voxels, g_state.fusionSeries.seriesInstanceUid);
      if (hit.data) return hit;
    }
    for (int i = 0; i < kMaxPanes; ++i) {
      if (!g_paneFusion[i].loaded) continue;
      const ThresholdVoxels hit =
          take(g_paneFusion[i].volume.voxels, g_paneFusion[i].series.seriesInstanceUid);
      if (hit.data) return hit;
    }
  } else {
    if (!g_state.series.slices.empty()) {
      const ThresholdVoxels hit = take(g_state.volumeVoxels, g_state.series.seriesInstanceUid);
      if (hit.data) return hit;
    }
    for (int i = 0; i < kMaxPanes; ++i) {
      if (!g_paneSeries[i].loaded || g_paneSeries[i].series.slices.empty()) continue;
      const ThresholdVoxels hit =
          take(g_paneSeries[i].volumeVoxels, g_paneSeries[i].series.seriesInstanceUid);
      if (hit.data) return hit;
    }
  }
  // Последний шанс, если UID не сошёлся (синтетика): объём той же размерности.
  if (state.usePet) {
    if (g_state.fusionVolume.voxels.size() == need)
      return ThresholdVoxels{g_state.fusionVolume.voxels.data(), need};
    for (int i = 0; i < kMaxPanes; ++i) {
      if (g_paneFusion[i].loaded && g_paneFusion[i].volume.voxels.size() == need)
        return ThresholdVoxels{g_paneFusion[i].volume.voxels.data(), need};
    }
  } else {
    if (g_state.volumeVoxels.size() == need)
      return ThresholdVoxels{g_state.volumeVoxels.data(), need};
    for (int i = 0; i < kMaxPanes; ++i) {
      if (g_paneSeries[i].loaded && g_paneSeries[i].volumeVoxels.size() == need)
        return ThresholdVoxels{g_paneSeries[i].volumeVoxels.data(), need};
    }
  }
  return {};
}

bool paneFusionLoaded(int pane);

void coregCapturePetPairForSubtract() {
  g_coreg.subtractPetsReady = false;
  g_coreg.subtractOldPet = pet::VolumeGrid{};
  g_coreg.subtractNewPet = pet::VolumeGrid{};
  auto take = [](int pane, pet::VolumeGrid& out) -> bool {
    if (pane == g_activeSeriesPane) {
      if (!g_state.fusionLoaded || g_state.fusionVolume.empty()) return false;
      if (g_state.fusionSeries.modality != "PT") return false;
      out = g_state.fusionVolume;
      return true;
    }
    if (pane < 0 || pane >= kMaxPanes) return false;
    if (!g_paneFusion[pane].loaded || g_paneFusion[pane].volume.empty()) return false;
    if (g_paneFusion[pane].series.modality != "PT") return false;
    out = g_paneFusion[pane].volume;
    return true;
  };
  // Pane 0 = Новое (A), Pane 1 = Старое (B).
  if (!take(0, g_coreg.subtractNewPet)) return;
  if (!take(1, g_coreg.subtractOldPet)) return;
  g_coreg.subtractPetsReady = true;
}


void swapBaseSeries(PaneSeries& slot) {
  std::swap(g_state.series, slot.series);
  std::swap(g_state.sliceCount, slot.sliceCount);
  std::swap(g_state.volumeVoxels, slot.volumeVoxels);
  std::swap(g_state.volumeWidth, slot.volumeWidth);
  std::swap(g_state.volumeHeight, slot.volumeHeight);
  std::swap(g_state.volumeDepth, slot.volumeDepth);
  std::swap(g_state.volumeTexture, slot.volumeTexture);
#ifdef _WIN32
  std::swap(g_state.volumeView, slot.volumeView);
#endif
  std::swap(g_state.windowWidth, slot.windowWidth);
  std::swap(g_state.windowLevel, slot.windowLevel);
  std::swap(g_state.windowAuto, slot.windowAuto);
  std::swap(g_state.title, slot.title);
  std::swap(g_state.memoryVolume, slot.memoryVolume);
  std::swap(g_niftiSource, slot.niftiSource);
  std::swap(g_niftiSourcePath, slot.niftiSourcePath);
  std::swap(g_niftiFrame, slot.niftiFrame);
  // Кэш едет вместе с серией. Раньше он очищался при каждой смене панели,
  // и листание в нескольких окнах заново декодировало каждый срез.
  std::swap(g_state.cache, slot.cache);
}

void swapPaneSeries(int pane) {
  if (pane < 0 || pane >= kMaxPanes) return;
  swapBaseSeries(g_paneSeries[pane]);
}

void activatePaneSeries(int pane) {
  // Протяжку ручки порогового VOI здесь НЕ отменяем: loadPane() зовёт эту
  // функцию для каждой панели при перерисовке, и в двухоконной раскладке
  // протяжка в одном окне тут же гибла на кадре соседнего. Серию в панели
  // меняет applySeriesToPane — там ручка и сбрасывается.
  if (pane == g_activeSeriesPane) return;
  if (g_activeSeriesPane >= 0) {
    swapPaneSeries(g_activeSeriesPane);
    swapPaneFusion(g_activeSeriesPane);
  }
  g_activeSeriesPane = -1;
  if (pane >= 0 && pane < kMaxPanes && g_paneSeries[pane].loaded) {
    swapPaneSeries(pane);
    swapPaneFusion(pane);
    g_activeSeriesPane = pane;
  }
}

void clearPaneSeries() {
  if (g_activeSeriesPane >= 0) {
    swapPaneSeries(g_activeSeriesPane);
    swapPaneFusion(g_activeSeriesPane);
    g_activeSeriesPane = -1;
  }
  for (int i = 0; i < kMaxPanes; ++i) {
    PaneSeries& slot = g_paneSeries[i];
    releaseVolumeTextures(slot);
    slot = PaneSeries{};
    g_paneFusion[i] = PaneFusion{};
  }
}

int g_layout = 1;       // rows * cols видимых панелей
int g_layoutRows = 1;
int g_layoutCols = 1;
int g_activePane = 0;
bool g_paneDirty[kMaxPanes] = {};   // пересчитать только изменившиеся панели
bool g_allPanesDirty = true;

void storePane(int index);
void restorePaneView(int index);

bool isCoregTabActive();

void setLayout(int rows, int cols) {
  g_layoutRows = std::clamp(rows, 1, 3);
  g_layoutCols = std::clamp(cols, 1, 3);
  // t73u: во вкладке «Коррегистрация» не больше 3 окон.
  if (g_layoutRows * g_layoutCols > 3 && isCoregTabActive()) {
    g_coreg.status = L"Во вкладке «Коррегистрация» не больше 3 окон";
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return;
  }
  const int previous = g_activePane;
  const int oldLayout = g_layout;
  g_layout = g_layoutRows * g_layoutCols;
  // Новое окно открывается пустым и ждёт свою серию.
  if (g_layout > oldLayout) {
    for (int i = oldLayout; i < g_layout && i < kMaxPanes; ++i) {
      if (!g_paneSeries[i].loaded) g_panes[i].layer = 2;
    }
  }
  if (g_activePane >= g_layout) {
    storePane(previous);
    g_activePane = 0;
    restorePaneView(0);
  }
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  storePane(g_activePane);   // новая панель сразу знает свой вид и pan/zoom
}

RECT paneRect(int index, int width, int height) {
  const int topY = contentTopY();
  const int top = height > topY + 1 ? topY : 0;
  const int h = std::max(height - top, 1);
  // Боковая панель серий отнимает место у кадров, а не рисуется поверх них.
  const int left = seriesPanelEffectiveVisible() && width >= kSeriesPanelWidth + 140
                       ? kSeriesPanelWidth : 0;
  const int rightInset = moduleReportPanelRightInset(width);
  const int w = std::max(width - left - rightInset, 1);
  const int rows = std::clamp(g_layoutRows, 1, 3);
  const int cols = std::clamp(g_layoutCols, 1, 3);
  const int col = index % cols;
  const int row = index / cols;
  const int x0 = left + w * col / cols;
  const int x1 = left + w * (col + 1) / cols;
  const int y0 = top + h * row / rows;
  const int y1 = top + h * (row + 1) / rows;
  return RECT{x0, y0, std::max(x0 + 1, x1), std::max(y0 + 1, y1)};
}

int paneAt(int x, int y) {
  RECT rect{};
  GetClientRect(g_state.window, &rect);
  for (int i = 0; i < g_layout; ++i) {
    POINT point{x, y};
    const RECT area = paneRect(i, rect.right - rect.left, rect.bottom - rect.top);
    if (PtInRect(&area, point)) return i;
  }
  return -1;
}

RECT g_paneCloseRects[kMaxPanes] = {};

void releasePaneSeriesSlot(int pane) {
  if (pane < 0 || pane >= kMaxPanes) return;
  if (g_activeSeriesPane == pane) {
    swapPaneSeries(pane);
    swapPaneFusion(pane);
    g_activeSeriesPane = -1;
  }
  PaneSeries& slot = g_paneSeries[pane];
  releaseVolumeTextures(slot);
  slot = PaneSeries{};
  g_paneFusion[pane] = PaneFusion{};
}

void clearSharedSeriesIfUnused() {
  if (g_activeSeriesPane >= 0) return;
  for (int i = 0; i < kMaxPanes; ++i) {
    if (g_paneSeries[i].loaded) return;
  }
  g_state.series = pet::DicomSeries{};
  g_state.sliceCount = 0;
  g_state.sliceIndex = 0;
  g_state.cache.clear();
  g_state.title.clear();
  releaseVolumeTextures(g_state);
  g_state.volumeVoxels.clear();
  g_state.volumeWidth = 0;
  g_state.volumeHeight = 0;
  g_state.volumeDepth = 0;
  g_state.memoryVolume = false;
  g_niftiSource = pet::NiftiVolume{};
  g_niftiSourcePath.clear();
  g_niftiFrame = 0;
  g_state.fusionLoaded = false;
  g_state.fusionVisible = false;
  g_state.fusionDisplay = false;
  g_state.fusionSubtract = false;
  g_state.fusionSeries = pet::DicomSeries{};
  g_state.fusionVolume = pet::VolumeGrid{};
  g_state.fusionParams = pet::FusionParams{};
  g_state.suv = pet::SuvCalibration{};
  g_state.suvLbm = pet::SuvCalibration{};
  g_state.suvMode = kSuvBw;
  g_state.suvPeak = 0.0;
}

void fitLayoutForCount(int count) {
  count = std::clamp(count, 1, kMaxPanes);
  int rows = 1;
  int cols = 1;
  if (count <= 1) {
    rows = 1;
    cols = 1;
  } else if (count == 2) {
    rows = 1;
    cols = 2;
  } else if (count == 3) {
    rows = 1;
    cols = 3;
  } else if (count == 4) {
    rows = 2;
    cols = 2;
  } else if (count <= 6) {
    rows = 2;
    cols = 3;
  } else {
    rows = 3;
    cols = 3;
  }
  g_layoutRows = rows;
  g_layoutCols = cols;
  g_layout = rows * cols;
  for (int i = count; i < g_layout && i < kMaxPanes; ++i) {
    if (!g_paneSeries[i].loaded) {
      g_panes[i] = Pane{};
      g_panes[i].layer = 2;
    }
  }
}

void closeViewerPane(int pane) {
  if (pane < 0 || pane >= g_layout) return;
  storePane(g_activePane);

  if (g_layout <= 1) {
    releasePaneSeriesSlot(0);
    clearSharedSeriesIfUnused();
    g_panes[0] = Pane{};
    g_panes[0].layer = 2;
    g_activePane = 0;
    g_allPanesDirty = true;
    g_state.sliceDirty = true;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return;
  }

  if (g_activeSeriesPane >= 0) {
    swapPaneSeries(g_activeSeriesPane);
    swapPaneFusion(g_activeSeriesPane);
    g_activeSeriesPane = -1;
  }

  const int oldLayout = g_layout;
  // Сдвигаем закрываемую панель в конец через swap (COM-указатели нельзя
  // копировать/move-ить побайтово — иначе двойной Release).
  for (int i = pane; i < oldLayout - 1; ++i) {
    std::swap(g_panes[i], g_panes[i + 1]);
    std::swap(g_paneSeries[i], g_paneSeries[i + 1]);
    std::swap(g_paneFusion[i], g_paneFusion[i + 1]);
  }
  releasePaneSeriesSlot(oldLayout - 1);
  g_panes[oldLayout - 1] = Pane{};

  const int kept = oldLayout - 1;
  int newActive = g_activePane;
  if (newActive == pane) newActive = std::min(pane, std::max(0, kept - 1));
  else if (newActive > pane) --newActive;
  newActive = std::clamp(newActive, 0, std::max(0, kept - 1));

  fitLayoutForCount(std::max(1, kept));
  g_activePane = newActive;
  restorePaneView(g_activePane);
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}


void restorePaneView(int index) {
  if (index < 0 || index >= kMaxPanes) return;
  const Pane& pane = g_panes[index];
  g_state.viewMode = pane.viewMode;
  g_state.mipMode = pane.mipMode;
  g_state.sliceIndex = pane.sliceIndex;
  g_state.mprIndex = pane.mprIndex;
  g_state.panX = pane.panX;
  g_state.panY = pane.panY;
  g_state.imageZoom = pane.zoom;
  g_state.map = pane.map;
}

void storePane(int index) {
  if (index < 0 || index >= kMaxPanes) return;
  Pane& pane = g_panes[index];
  pane.viewMode = g_state.viewMode;
  pane.mipMode = g_state.mipMode;
  pane.sliceIndex = g_state.sliceIndex;
  pane.mprIndex = g_state.mprIndex;
  pane.panX = g_state.panX;
  pane.panY = g_state.panY;
  pane.zoom = g_state.imageZoom;
  pane.map = g_state.map;
}

void loadPane(int index) {
  if (index < 0 || index >= kMaxPanes) return;
  activatePaneSeries(index);
  const Pane& pane = g_panes[index];
  g_state.viewMode = pane.viewMode;
  g_state.mipMode = pane.mipMode;
  g_state.sliceIndex = pane.sliceIndex;
  g_state.mprIndex = pane.mprIndex;
  g_state.panX = pane.panX;
  g_state.panY = pane.panY;
  g_state.imageZoom = pane.zoom;
  g_state.map = pane.map;
  // Текстуры общие, поэтому кадр каждой панели считается заново перед выводом.
  g_state.sliceDirty = true;
}

// Синхронизация окон как в RadiAnt: off — каждое окно живёт само, plane —
// окна одной плоскости (аксиальные с аксиальными и т. д.), all — все окна.
// Pan, зум и листание применяются к связанным окнам одной операцией.
int g_syncMode = 1;

struct ManualSyncAnchor {
  bool valid = false;
  std::string seriesUid;
  int viewMode = 0;
  int planeClass = -1;
  double lpsPosMm = 0.0;
};
ManualSyncAnchor g_syncAnchors[kMaxPanes];

void clearSyncAnchors() {
  for (ManualSyncAnchor& a : g_syncAnchors) a = ManualSyncAnchor{};
}
void captureSyncAnchors();

const wchar_t* syncModeName() {
  return g_syncMode == 0 ? L"синхронизация выкл"
                         : (g_syncMode == 1 ? L"синхронизация по плоскости" : L"синхронизация всех окон");
}

int panePlaneClass(int pane);

bool paneLinked(int a, int b) {
  if (a == b) return true;
  if (a < 0 || b < 0 || a >= g_layout || b >= g_layout) return false;
  if (g_syncMode == 2) return true;
  if (g_syncMode == 1) {
    // Одна заявленная плоскость (обе аксиальные и т.п.), а не просто одинаковый viewMode:
    // два стека с viewMode=0 могут быть аксиал и сагиттальный.
    const int ca = panePlaneClass(a);
    const int cb = panePlaneClass(b);
    return ca >= 0 && ca == cb;
  }
  return false;
}

// Сдвиг/зум активного окна и всех связанных. Храним и в g_state (активное
// окно), и в панелях: отрисовка каждой панели берёт свои значения.
void applyPanZoom(float panX, float panY, float zoom) {
  g_state.panX = panX;
  g_state.panY = panY;
  g_state.imageZoom = zoom;
  for (int i = 0; i < g_layout; ++i) {
    if (!paneLinked(g_activePane, i)) continue;
    g_panes[i].panX = panX;
    g_panes[i].panY = panY;
    g_panes[i].zoom = zoom;
  }
  g_state.sliceDirty = true;
  for (int i = 0; i < kMaxPanes; ++i) g_paneDirty[i] = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

// --- Extensible workspace tabs (t64u / t65u) ---
// Tab 0 = permanent «Просмотр». Modules open their own result tabs
// (first: «Коррегистрация»). Each tab owns isolated viewport state
// (layout/panes/series/fusion/subtract/annotations); tools stay shared.

constexpr int kTabBarHeight = 25;  // t79u: чуть ниже, больше места объёму
constexpr int kCoregBarCompact = 32;
constexpr int kCoregBarSetup = 112;

enum class WorkspaceKind { View = 0, Module = 1 };

struct WorkspaceTab {
  std::wstring id;     // "view", "coreg", future module ids
  std::wstring title;  // label on the tab strip
  WorkspaceKind kind = WorkspaceKind::View;
  bool closable = false;
  bool occupied = false;  // true ⇒ state packed here (tab not active)

  int layout = 1;
  int layoutRows = 1;
  int layoutCols = 1;
  int activePane = 0;
  int syncMode = 1;
  bool fusionSubtract = false;
  bool fusionVisible = true;
  bool seriesPanelVisible = true;  // sidebar visibility belongs to the tab
  pet::ColourMap map = pet::ColourMap::Gray;
  int suvMode = 0;
  Pane panes[kMaxPanes]{};
  PaneSeries baseSeries{};
  PaneSeries series[kMaxPanes]{};
  PaneFusion fusion[kMaxPanes]{};
  std::vector<Annotation> annotations;
  int selectedAnnotation = -1;

  // Hit-test rects for the tab strip (filled by drawWorkspaceTabs).
  RECT tabRect{};
  RECT closeRect{};
};

std::vector<WorkspaceTab> g_tabs;
int g_activeTab = 0;
int g_tabHover = -1;   // t77u
int g_tabPress = -1;   // t77u

void ensureWorkspaceInit();

bool isCoregTabActive() {
  if (g_tabs.size() < 2 || g_activeTab < 0 || g_activeTab >= static_cast<int>(g_tabs.size()))
    return false;
  return g_tabs[static_cast<std::size_t>(g_activeTab)].id == L"coreg";
}

int findWorkspaceTab(const std::wstring& id);
int openOrFocusModuleTab(const std::wstring& id, const std::wstring& title);
void closeWorkspaceTab(int index);
void switchWorkspaceTab(int index);
void packLiveIntoTab(WorkspaceTab& tab);
void unpackTabIntoLive(WorkspaceTab& tab);
void releaseTabResources(WorkspaceTab& tab);
void drawWorkspaceTabs(HDC dc, int width, int height);
bool handleWorkspaceTabClick(int x, int y);
void openCoregWorkspace();
void closeCoregWorkspace();

int contentTopY() {
  ensureWorkspaceInit();
  int y = kPanelHeight;
  if (g_tabs.size() > 1) y += kTabBarHeight;
  if (g_activeTab >= 0 && g_activeTab < static_cast<int>(g_tabs.size())) {
    const WorkspaceTab& tab = g_tabs[static_cast<std::size_t>(g_activeTab)];
    if (tab.id == L"coreg" && g_coreg.visible)
      y += g_coreg.compact ? kCoregBarCompact : kCoregBarSetup;
    // 3D toolbar floats at bottom of viewport — reclaim full top height.
    if (isModuleResultTabId(tab.id)) y += 38;
  }
  return y;
}

void ensureWorkspaceInit() {
  if (!g_tabs.empty()) return;
  WorkspaceTab view;
  view.id = L"view";
  view.title = L"Просмотр";
  view.kind = WorkspaceKind::View;
  view.closable = false;
  g_tabs.push_back(std::move(view));
  g_activeTab = 0;
}

int findWorkspaceTab(const std::wstring& id) {
  for (int i = 0; i < static_cast<int>(g_tabs.size()); ++i) {
    if (g_tabs[static_cast<std::size_t>(i)].id == id) return i;
  }
  return -1;
}

void workspaceParkActiveSeries() {
  if (g_activePane >= 0 && g_activePane < kMaxPanes) storePane(g_activePane);
  if (g_activeSeriesPane >= 0) {
    swapPaneSeries(g_activeSeriesPane);
    swapPaneFusion(g_activeSeriesPane);
    g_activeSeriesPane = -1;
  }
}

void releaseTabResources(WorkspaceTab& tab) {
  releaseVolumeTextures(tab.baseSeries);
  tab.baseSeries = PaneSeries{};
  for (int i = 0; i < kMaxPanes; ++i) {
    releaseVolumeTextures(tab.series[i]);
    tab.series[i] = PaneSeries{};
    tab.fusion[i] = PaneFusion{};
    tab.panes[i] = Pane{};
  }
  tab.annotations.clear();
  tab.selectedAnnotation = -1;
  tab.occupied = false;
  tab.layout = 1;
  tab.layoutRows = 1;
  tab.layoutCols = 1;
  tab.activePane = 0;
  tab.syncMode = 1;
  tab.fusionSubtract = false;
  tab.fusionVisible = true;
  tab.seriesPanelVisible = true;
  tab.map = pet::ColourMap::Gray;
  tab.suvMode = kSuvBw;
}

void packLiveIntoTab(WorkspaceTab& tab) {
  workspaceParkActiveSeries();
  tab.occupied = true;
  tab.layout = g_layout;
  tab.layoutRows = g_layoutRows;
  tab.layoutCols = g_layoutCols;
  tab.activePane = g_activePane;
  tab.syncMode = g_syncMode;
  tab.fusionSubtract = g_state.fusionSubtract;
  tab.fusionVisible = g_state.fusionVisible;
  tab.seriesPanelVisible = g_seriesPanel.visible;
  tab.map = g_state.map;
  tab.suvMode = g_state.suvMode;
  {
    // Park the tab's base g_state series (used by panes without a custom g_paneSeries slot)
    // so module/3D tabs never clobber Просмотр's base volume, cache, or Window/Level.
    PaneSeries blankBase{};
    swapBaseSeries(blankBase);
    std::swap(tab.baseSeries, blankBase);
    releaseVolumeTextures(blankBase);
    tab.baseSeries.loaded = true;
  }
  for (int i = 0; i < kMaxPanes; ++i) {
    tab.panes[i] = g_panes[i];
    g_panes[i] = Pane{};
    // COM textures travel by swap only.
    PaneSeries blankS{};
    PaneFusion blankF{};
    std::swap(g_paneSeries[i], blankS);  // blankS = former live
    std::swap(tab.series[i], blankS);    // tab.series = live; blankS = previous tab junk
    releaseVolumeTextures(blankS);
    std::swap(g_paneFusion[i], blankF);
    std::swap(tab.fusion[i], blankF);
  }
  tab.annotations.swap(g_annotations);
  g_annotations.clear();
  tab.selectedAnnotation = g_selectedAnnotation;
  g_selectedAnnotation = -1;
  g_layout = 1;
  g_layoutRows = 1;
  g_layoutCols = 1;
  g_activePane = 0;
  g_syncMode = 1;
  g_state.fusionSubtract = false;
  // live globals reset; unpack will restore the target tab's copy
}

void unpackTabIntoLive(WorkspaceTab& tab) {
  if (!tab.occupied) {
    for (int i = 0; i < kMaxPanes; ++i) {
      g_panes[i] = Pane{};
      // live series already empty after pack
    }
    g_annotations.clear();
    g_selectedAnnotation = -1;
    g_layout = 1;
    g_layoutRows = 1;
    g_layoutCols = 1;
    g_activePane = 0;
    g_syncMode = 1;
    g_state.fusionSubtract = false;
    g_state.fusionVisible = false;
    g_state.map = pet::ColourMap::Gray;
    g_state.suvMode = kSuvBw;
    // Модульная вкладка по умолчанию без сайдбара серий (t66u / t69u).
    g_seriesPanel.visible = (tab.kind == WorkspaceKind::View);
    g_activeSeriesPane = -1;
    return;
  }
  g_layout = std::max(tab.layout, 1);
  g_layoutRows = std::clamp(tab.layoutRows, 1, 3);
  g_layoutCols = std::clamp(tab.layoutCols, 1, 3);
  g_layout = g_layoutRows * g_layoutCols;
  g_activePane = std::clamp(tab.activePane, 0, std::max(g_layout - 1, 0));
  g_syncMode = tab.syncMode;
  g_state.fusionSubtract = tab.fusionSubtract;
  g_state.fusionVisible = tab.fusionVisible;
  g_seriesPanel.visible = tab.seriesPanelVisible;
  g_state.map = tab.map;
  g_state.suvMode = tab.suvMode;
  if (tab.baseSeries.loaded) {
    PaneSeries blankBase{};
    std::swap(tab.baseSeries, blankBase);
    swapBaseSeries(blankBase);
    releaseVolumeTextures(blankBase);
  }
  for (int i = 0; i < kMaxPanes; ++i) {
    g_panes[i] = tab.panes[i];
    PaneSeries blankS{};
    PaneFusion blankF{};
    std::swap(tab.series[i], blankS);
    std::swap(g_paneSeries[i], blankS);
    std::swap(tab.fusion[i], blankF);
    std::swap(g_paneFusion[i], blankF);
  }
  g_annotations.swap(tab.annotations);
  tab.annotations.clear();
  g_selectedAnnotation = tab.selectedAnnotation;
  tab.selectedAnnotation = -1;
  tab.occupied = false;
  g_activeSeriesPane = -1;
  if (g_activePane >= 0 && g_activePane < g_layout && g_paneSeries[g_activePane].loaded) {
    activatePaneSeries(g_activePane);
  }
  restorePaneView(g_activePane);
}

void switchWorkspaceTab(int index) {
  ensureWorkspaceInit();
  if (index < 0 || index >= static_cast<int>(g_tabs.size())) return;
  if (index == g_activeTab) return;
  packLiveIntoTab(g_tabs[static_cast<std::size_t>(g_activeTab)]);
  unpackTabIntoLive(g_tabs[static_cast<std::size_t>(index)]);
  clearSyncAnchors();
  g_activeTab = index;
  // Окно инструментов — часть «Просмотра»: на 3D и вкладках результатов
  // модуля оно закрывается, чтобы не висеть поверх чужого вида.
  if (g_tabs[static_cast<std::size_t>(g_activeTab)].id != L"view") g_toolsPanel.visible = false;
  g_coreg.chromeHover = -1;
  g_coreg.chromePress = -1;
  g_vol3d.chromeHover = -1;
  g_vol3d.chromePress = -1;
  // Coreg chrome only while that module tab is active (t69u: Просмотр не трогаем).
  if (g_tabs[static_cast<std::size_t>(g_activeTab)].id == L"coreg") {
    g_coreg.visible = true;
  } else {
    // Не сбрасываем linkParams/grids — они нужны при возврате на вкладку.
    // visible=false чтобы contentTopY/Просмотр не получали chrome корегистрации.
    g_coreg.visible = false;
    g_coreg.busy = false;
  }
  if (g_tabs[static_cast<std::size_t>(g_activeTab)].id == L"3d") {
    g_vol3d.visible = true;
    vol3dSyncProjectionState();
  } else {
    g_vol3d.visible = false;
    g_vol3d.autoSpin = false;
    g_vol3d.interacting = false;
  }
  ++g_frameEpoch;
  for (int i = 0; i < kMaxPanes; ++i) g_paneDirty[i] = true;
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

int openOrFocusModuleTab(const std::wstring& id, const std::wstring& title) {
  ensureWorkspaceInit();
  int idx = findWorkspaceTab(id);
  if (idx < 0) {
    WorkspaceTab tab;
    tab.id = id;
    tab.title = title;
    tab.kind = WorkspaceKind::Module;
    tab.closable = true;
    tab.occupied = false;
    tab.seriesPanelVisible = false;  // t66u: no series sidebar in module tabs
    tab.fusionVisible = false;
    g_tabs.push_back(std::move(tab));
    idx = static_cast<int>(g_tabs.size()) - 1;
  } else if (!title.empty()) {
    g_tabs[static_cast<std::size_t>(idx)].title = title;
  }
  switchWorkspaceTab(idx);
  return idx;
}

void closeWorkspaceTab(int index) {
  ensureWorkspaceInit();
  if (index <= 0 || index >= static_cast<int>(g_tabs.size())) return;  // never close view
  if (!g_tabs[static_cast<std::size_t>(index)].closable) return;
  const std::wstring id = g_tabs[static_cast<std::size_t>(index)].id;
  if (g_activeTab == index) {
    switchWorkspaceTab(0);
  } else if (g_activeTab > index) {
    --g_activeTab;
  }
  // If the closed tab was inactive, its state is still packed — release.
  // If it was active, we already switched away and packed it into the vector
  // entry before switch… actually switch packs the OLD active (module) into
  // that tab, then unpacks view. So the module tab now holds packed state.
  releaseTabResources(g_tabs[static_cast<std::size_t>(index)]);
  g_tabs.erase(g_tabs.begin() + index);
  if (g_activeTab >= static_cast<int>(g_tabs.size())) g_activeTab = 0;
  if (id == L"coreg") {
    resetCoregistration();
    g_coreg.visible = false;
    g_coreg.compact = false;
  }
  if (id == L"3d") {
    g_vol3d.visible = false;
    g_vol3d.autoSpin = false;
    g_vol3d.interacting = false;
    g_state.mipMode = false;
    g_state.traceDisplay = false;
    g_state.viewMode = 0;
  }
  if (isModuleResultTabId(id)) {
    removeModuleResultTabState(id);
  }
  ++g_frameEpoch;
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

void closeCoregWorkspace() {
  const int idx = findWorkspaceTab(L"coreg");
  if (idx >= 0) closeWorkspaceTab(idx);
}

void applyVolumeWindow();

// t78u: окно RadiAnt для ПЭТ-инверсии по процентилям положительных вокселей:
// воздух (0) — чисто белый, мягкие ткани — нежно-серые, печень — средне-серая,
// мозг/мочевой пузырь/очаги (верхний порог) — чётко чёрные.
void vol3dApplyPetInvertWindow(int preset = 0) {
  if (g_state.volumeVoxels.empty()) ensureVolume();
  std::vector<int> pos;
  int maxVal = 0;
  const std::size_t n = g_state.volumeVoxels.size();
  const std::size_t step = std::max<std::size_t>(1, n / 250000);
  pos.reserve(std::min<std::size_t>(n / step + 1, 260000));
  for (std::size_t i = 0; i < n; i += step) {
    const int v = static_cast<int>(g_state.volumeVoxels[i]);
    if (v > maxVal) maxVal = v;
    if (v > 0) pos.push_back(v);
  }
  double high = 1000.0;
  if (!pos.empty()) {
    std::sort(pos.begin(), pos.end());
    // 0: стандарт (RadiAnt ~99.5%), 1: контраст (98.5%), 2: мягкий (99.9%)
    const double pct = preset == 1 ? 0.985 : (preset == 2 ? 0.999 : 0.995);
    const std::size_t idx = std::min(pos.size() - 1,
                                     static_cast<std::size_t>(pos.size() * pct));
    high = std::max<double>(pos[idx], maxVal * (preset == 1 ? 0.25 : 0.35));
  } else if (maxVal > 0) {
    high = static_cast<double>(maxVal);
  }
  high = std::max(high, 10.0);
  // low = 0 => level = high/2, width = high.
  g_state.windowWidth = static_cast<float>(high);
  g_state.windowLevel = static_cast<float>(high * 0.5);
  g_state.windowAuto = true;
}

void vol3dApplyMrBrainWindow() {
  if (g_state.volumeVoxels.empty()) ensureVolume();
  std::vector<int> vals;
  int maxVal = 0;
  const std::size_t n = g_state.volumeVoxels.size();
  const std::size_t step = std::max<std::size_t>(1, n / 250000);
  vals.reserve(std::min<std::size_t>(n / step + 1, 260000));
  for (std::size_t i = 0; i < n; i += step) {
    const int v = static_cast<int>(g_state.volumeVoxels[i]);
    if (v > maxVal) maxVal = v;
  }
  const int noiseFloor = std::max(1, maxVal / 25);
  for (std::size_t i = 0; i < n; i += step) {
    const int v = static_cast<int>(g_state.volumeVoxels[i]);
    if (v > noiseFloor) vals.push_back(v);
  }
  if (vals.size() >= 32) {
    std::sort(vals.begin(), vals.end());
    const double p10 = static_cast<double>(vals[vals.size() * 10 / 100]);
    const double p98 = static_cast<double>(vals[vals.size() * 98 / 100]);
    const double span = std::max(p98 - p10, 10.0);
    const double low = std::max(0.0, p10 - 0.12 * span);
    const double high = std::max(p98, low + 10.0);
    g_state.windowWidth = static_cast<float>(high - low);
    g_state.windowLevel = static_cast<float>(0.5 * (low + high));
    g_state.windowAuto = true;
  } else {
    applyVolumeWindow();
  }
}

void vol3dApplySmartDefaults() {
  const std::string mod = g_state.series.modality;
  if (mod == "PT") {
    g_vol3d.mode = 2;
    g_vol3d.petPreset = 0;
    vol3dApplyPetInvertWindow(0);
    g_state.map = pet::ColourMap::Gray;
    g_vol3d.status = L"ПЭТ MIP (инверсия): белый фон, чёрные очаги";
  } else if (mod == "CT") {
    g_vol3d.mode = 1;
    g_vol3d.vrPreset = 0;
    g_state.windowLevel = 300.0f;
    g_state.windowWidth = 1500.0f;
    g_vol3d.status = L"3D VR — Кости";
  } else {
    g_vol3d.mode = 1;
    // MR (T1 FSPGR / MPRAGE / BRAVO): dedicated Brain preset with normalized percentile W/L + skull-strip.
    g_vol3d.vrPreset = 5;
    vol3dApplyMrBrainWindow();
    if (vol3dApplyMrSkullStrip(true)) {
      g_vol3d.status = L"Череп убран (МРТ)";
    } else {
      g_vol3d.status = L"3D VR — Мозг";
    }
  }
  g_vol3d.cinematicSpp = 0;
  g_vol3d.cinematicStateHash = 0;
  g_vol3d.clipEnabled = false;
  g_vol3d.clipMin[0] = g_vol3d.clipMin[1] = g_vol3d.clipMin[2] = 0.f;
  g_vol3d.clipMax[0] = g_vol3d.clipMax[1] = g_vol3d.clipMax[2] = 1.f;
  g_vol3d.autoSpin = false;
  g_vol3d.scissorActive = false;
  g_vol3d.lassoActive = false;
  g_vol3d.lassoScreenPts.clear();
  g_state.mipYaw = 25.0;
  g_state.mipPitch = 15.0;
  g_state.mipZoom = 1.0;
  g_state.imageZoom = 1.0f;
  g_state.panX = 0.0f;
  g_state.panY = 0.0f;
}

void vol3dSyncProjectionState() {
  if (!g_vol3d.visible) return;
  g_state.mipMode = true;
  // t77u: 3D-вкладка не должна тащить 2D-фьюжн/colourView поверх трейса.
  g_state.fusionVisible = false;
  g_state.fusionDisplay = false;
  g_state.sliceIsColour = false;
  if (g_vol3d.mode == 1 || g_vol3d.mode == 3) {
    g_state.viewMode = 5;
  } else {
    g_state.viewMode = 4;
  }
  if (g_vol3d.mode == 0) {
    g_state.map = static_cast<pet::ColourMap>(std::clamp(g_vol3d.mipMap, 0, 2));
  } else if (g_vol3d.mode == 2) {
    // Инверсия рисуется в PSTrace / CPU RGB — серая карта ок.
    g_state.map = pet::ColourMap::Gray;
  }
  g_state.sliceDirty = true;
  g_allPanesDirty = true;
}

void openVol3dWorkspace() {
  const std::wstring before = liveViewIsolationFingerprint();
  // Ensure g_state holds the currently active pane's series before snapshotting.
  if (g_activePane >= 0 && g_activePane < g_layout) {
    activatePaneSeries(g_activePane);
  }
  pet::DicomSeries seriesCopy = g_state.series;
  const std::wstring titleCopy = g_state.title;
  const bool memVol = g_state.memoryVolume;
  const float ww = g_state.windowWidth;
  const float wl = g_state.windowLevel;
  const int sliceCount = g_state.sliceCount > 0 ? g_state.sliceCount
                                                : static_cast<int>(seriesCopy.slices.size());
  const int sliceIdxCopy = g_state.sliceIndex;
  const std::size_t expectedVoxels =
      (seriesCopy.width > 0 && seriesCopy.height > 0 && sliceCount > 0)
          ? static_cast<std::size_t>(seriesCopy.width) *
                static_cast<std::size_t>(seriesCopy.height) *
                static_cast<std::size_t>(sliceCount)
          : 0;
  std::vector<std::int16_t> voxelsCopy;
  int vw = 0, vh = 0, vd = 0;
  if (memVol || (expectedVoxels > 0 && g_state.volumeVoxels.size() == expectedVoxels &&
                 g_state.volumeWidth == seriesCopy.width &&
                 g_state.volumeHeight == seriesCopy.height &&
                 g_state.volumeDepth == sliceCount)) {
    voxelsCopy = g_state.volumeVoxels;
    vw = g_state.volumeWidth;
    vh = g_state.volumeHeight;
    vd = g_state.volumeDepth;
  }
  const bool hadSeries = !seriesCopy.slices.empty() || memVol || !voxelsCopy.empty();

  openOrFocusModuleTab(L"3d", L"3D");
  g_vol3d.visible = true;
  g_seriesPanel.visible = false;
  setLayout(1, 1);

  if (hadSeries) {
    // Drop any leftover pane slots and decoded slice cache from an earlier 3D session
    // so ensureVolume() never mixes slices across series.
    clearPaneSeries();
    drainSlicePrefetch();
    g_state.cache.clear();
    releaseVolumeTextures(g_state);
    g_state.series = std::move(seriesCopy);
    g_state.volumeVoxels = std::move(voxelsCopy);
    g_state.volumeWidth = vw;
    g_state.volumeHeight = vh;
    g_state.volumeDepth = vd;
    g_state.memoryVolume = memVol;
    g_state.sliceCount = sliceCount > 0 ? sliceCount
                                        : (vd > 0 ? vd : static_cast<int>(g_state.series.slices.size()));
    g_state.sliceIndex = std::clamp(sliceIdxCopy, 0, std::max(0, g_state.sliceCount - 1));
    g_state.windowWidth = ww;
    g_state.windowLevel = wl;
    g_state.title = !titleCopy.empty()
                        ? titleCopy
                        : widen(g_state.series.description.empty() ? g_state.series.modality
                                                                   : g_state.series.description);
    g_state.synthetic = false;
    g_activeSeriesPane = -1;
    if (!ensureVolume()) {
      g_vol3d.status = L"Нет объёма для 3D";
    }
    if (g_state.window) updateTitle(g_state.window, 0.0);
  }

  // Clear any leftover pane-local fusion so renderOne never prefers colourView.
  g_paneFusion[0] = PaneFusion{};
  g_state.fusionVisible = false;
  g_state.fusionDisplay = false;
  g_state.sliceIsColour = false;
  vol3dApplySmartDefaults();
  vol3dSyncProjectionState();
  g_vol3d.viewIsolationAtOpen = before;
  g_vol3d.status += L" · ЛКМ вращение · ПКМ окно · колесо зум";
}

void closeVol3dWorkspace() {
  const int idx = findWorkspaceTab(L"3d");
  if (idx >= 0) closeWorkspaceTab(idx);
}

void openCoregWorkspace() {
  openOrFocusModuleTab(L"coreg", L"Коррегистрация");
  g_coreg.visible = true;
  g_coreg.compact = false;
  // Сайдбар серий — только у «Просмотр»; на модуле скрыт (не трогаем snapshot вкладки 0).
  g_seriesPanel.visible = false;
  if (g_seriesPanel.records.empty() && !g_seriesPanel.root.empty())
    refreshSeriesList(widen(g_seriesPanel.root));
  coregSmartAutoSelect();
  coregEnsureRecordsDistinct();
  g_coreg.compareMode = true;
  g_coreg.applyNeighbor = false;
  if (g_coreg.status.empty() || g_coreg.status.find(L"Сброшено") != std::wstring::npos) {
    g_coreg.status = (g_coreg.uiMode == 0)
                         ? L"Сравнение: объёмы → «Скоррегистрировать»"
                         : L"Вычитание: А/Б → «Скоррегистрировать»";
  }
  ++g_frameEpoch;
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

void drawWorkspaceTabs(HDC dc, int width, int height) {
  (void)height;
  ensureWorkspaceInit();
  for (WorkspaceTab& tab : g_tabs) tab.tabRect = tab.closeRect = {};
  if (g_tabs.size() <= 1) return;

  const int top = kPanelHeight;
  const int bottom = top + kTabBarHeight;
  RECT bar{0, top, width, bottom};
  HBRUSH bg = CreateSolidBrush(ui_tokens::kChromeBg);
  FillRect(dc, &bar, bg);
  DeleteObject(bg);
  HPEN edge = CreatePen(PS_SOLID, 1, ui_tokens::kBorderSubtle);
  HGDIOBJ oldPen = SelectObject(dc, edge);
  MoveToEx(dc, 0, bottom - 1, nullptr);
  LineTo(dc, width, bottom - 1);
  SelectObject(dc, oldPen);
  DeleteObject(edge);

  SetBkMode(dc, TRANSPARENT);
  int x = 10;
  for (int i = 0; i < static_cast<int>(g_tabs.size()); ++i) {
    WorkspaceTab& tab = g_tabs[static_cast<std::size_t>(i)];
    const bool active = (i == g_activeTab);
    const bool hover = (i == g_tabHover);
    const bool press = (i == g_tabPress);
    const int textW = static_cast<int>(tab.title.size()) * 8 + 26;
    const int w = std::clamp(textW, 96, 184) + (tab.closable ? 22 : 0);
    tab.tabRect = RECT{x, top + 2, x + w, bottom - 3};
    const COLORREF fill = active
                              ? ui_tokens::kAccentActiveFill
                              : (press ? ui_tokens::kSurfacePress
                                       : (hover ? ui_tokens::kSurfaceHover : ui_tokens::kSurfacePill));
    const COLORREF border = active
                                ? ui_tokens::kAccent
                                : (hover ? ui_tokens::kBorderHover : ui_tokens::kBorderSubtle);
    ui_tokens::drawRoundedBox(dc, tab.tabRect, 6, fill, border, 1);
    if (active) {
      HPEN pen = CreatePen(PS_SOLID, 2, ui_tokens::kAccent);
      HGDIOBJ op = SelectObject(dc, pen);
      MoveToEx(dc, tab.tabRect.left + 8, tab.tabRect.bottom - 1, nullptr);
      LineTo(dc, tab.tabRect.right - 8, tab.tabRect.bottom - 1);
      SelectObject(dc, op);
      DeleteObject(pen);
    }
    SetTextColor(dc, active || press ? ui_tokens::kTextPrimary
                                     : (hover ? ui_tokens::kTextPrimary : ui_tokens::kTextSecondary));
    RECT tr = tab.tabRect;
    if (tab.closable) tr.right -= 20;
    DrawTextW(dc, tab.title.c_str(), -1, &tr,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (tab.closable) {
      tab.closeRect = RECT{tab.tabRect.right - 20, tab.tabRect.top + 3, tab.tabRect.right - 4,
                           tab.tabRect.bottom - 3};
      SetTextColor(dc, active ? ui_tokens::kTextPrimary : ui_tokens::kTextMuted);
      DrawTextW(dc, L"×", -1, &tab.closeRect,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    x += w + 6;
  }
}

bool handleWorkspaceTabClick(int x, int y) {
  ensureWorkspaceInit();
  if (g_tabs.size() <= 1) return false;
  auto inside = [](const RECT& r, int x, int y) {
    return r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom;
  };
  for (int i = 0; i < static_cast<int>(g_tabs.size()); ++i) {
    WorkspaceTab& tab = g_tabs[static_cast<std::size_t>(i)];
    if (tab.closable && inside(tab.closeRect, x, y)) {
      closeWorkspaceTab(i);
      return true;
    }
    if (inside(tab.tabRect, x, y)) {
      switchWorkspaceTab(i);
      return true;
    }
  }
  if (y >= kPanelHeight && y < kPanelHeight + kTabBarHeight) return true;
  return false;
}

// Второе окно для Ctrl+клика по серии: копия текущего вида, а для ПЭТ —
// панель, которая рисует только ПЭТ-слой, без подложки.
void openSeriesInSecondPane(bool petOnly) {
  if (g_layout < 2) setLayout(1, 2);
  g_activePane = 1;
  restorePaneView(1);
  g_panes[1].viewMode = g_panes[0].viewMode;
  g_panes[1].mipMode = g_panes[0].mipMode;
  g_panes[1].mprIndex = g_panes[0].mprIndex;
  g_panes[1].sliceIndex = g_panes[0].sliceIndex;
  g_panes[1].layer = petOnly ? 1 : -1;
  g_panes[1].map = pet::ColourMap::Gray;
  g_panes[1].invert = false;
  g_state.map = g_panes[1].map;
  g_paneDirty[1] = true;
  g_state.sliceDirty = true;
}

// Переключение активной панели: вид текущей сохраняем, у новой подхватываем её.
// Без этого ввод уходил в вид прежней панели и затирал режим той, по которой
// щёлкнули: протяжка в стековой панели начинала крутить камеру соседней MIP.
void syncSeriesListToActivePane() {
  const int pane = g_activePane;
  if (pane < 0 || pane >= g_layout) return;
  if (g_panes[pane].layer == 2) return;
  std::string uid;
  if (g_paneSeries[pane].loaded) {
    uid = (g_activeSeriesPane == pane) ? g_state.series.seriesInstanceUid
                                       : g_paneSeries[pane].uid;
  } else {
    uid = g_state.series.seriesInstanceUid;
  }
  if (uid.empty()) return;
  const int selected = seriesPanelIndex(uid);
  if (selected >= 0) {
    g_seriesPanel.selected = selected;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  }
}

void activatePane(int index) {
  if (index < 0 || index >= g_layout) return;
  if (index != g_activePane) {
    storePane(g_activePane);
    g_activePane = index;
    restorePaneView(index);
    activatePaneSeries(index);
    g_state.sliceDirty = true;
  } else {
    activatePaneSeries(index);
  }
  syncSeriesListToActivePane();
}

const wchar_t* toolName(MeasureTool tool) {
  switch (tool) {
    case kToolRuler: return L"Линейка";
    case kToolRoi: return L"ROI";
    case kToolVoi: return L"VOI";
    case kToolPan: return L"Перемещение";
    case kToolZoom: return L"Масштаб";
    case kToolCursor3d: return L"3D-курсор";
    case kToolThresholdVoi: return L"VOI по порогу";
    case kToolArea: return L"Площадь (ROI)";
    case kToolAngle: return L"Угол";
    case kToolArrow: return L"Стрелка";
    case kToolPencil: return L"Карандаш";
    default: return L"Нет";
  }
}

enum PanelAction {
  kActionStack = 0,
  kActionAxial,
  kActionCoronal,
  kActionSagittal,
  kActionMip,
  kActionVr,
  kActionFusion,
  kActionMap,
  kActionAutoWindow,
  kActionOpen,
  kActionLayout,
  kActionRuler,
  kActionRoi,
  kActionVoi,
  kActionClear,
  kActionThreshold,
  kActionSeries,
  kActionPan,
  kActionZoom,
  kActionCursor3d,
  kActionPacs,
  kActionTools,
  kActionSync,
  kActionExport,
  kActionAnalyze,
  kActionInvert,
  kActionTransform,
  kActionNewWindow,
  kActionArea,
  kActionAngle,
  kActionArrow,
  kActionPencil,
  kActionAbout,
  kActionLanguage,
  kActionCount
};

struct PanelButton {
  const wchar_t* label;   // подсказка в строке состояния
  int action;
  RECT rect;
  bool separatorBefore;
  bool hidden = false;    // старые отдельные кнопки измерений ушли в меню   // тонкая черта слева отделяет группу
};

PanelButton g_panelButtons[kActionCount] = {
    {L"Стек: листать срезы колесом", kActionStack, {}, false},
    {L"Аксиальная плоскость", kActionAxial, {}, true},
    {L"Корональная плоскость", kActionCoronal, {}, false},
    {L"Сагиттальная плоскость", kActionSagittal, {}, false},
    {L"3D MPR (F2): косые плоскости, срез / MIP / Avg / MinIP, измерения, CPR", kActionMip, {}, true},
    {L"VR: ЛКМ — поворот, Ctrl+колесо — окно", kActionVr, {}, false},
    {L"ПЭТ/МРТ фьюжн", kActionFusion, {}, true},
    {L"Карта цвета: серая, hot iron, радужная", kActionMap, {}, false},
    {L"Авто-окно по объёму", kActionAutoWindow, {}, false},
    {L"Открыть серию", kActionOpen, {}, true},
    {L"Раскладка: выбрать сетку окон (кнопка панели)", kActionLayout, {}, false},
    {L"Измерения: L линейка, E эллипс, S сфера, V порог; B — листать срезы", kActionRuler, {}, true},
    {L"", kActionRoi, {}, false, true},
    {L"", kActionVoi, {}, false, true},
    {L"", kActionClear, {}, false, true},
    {L"", kActionThreshold, {}, false, true},
    {L"Серии исследования: клик — открыть, перетащить на кадр — фьюжн", kActionSeries, {}, false},
    {L"Перемещение картинки (M): тяните ЛКМ", kActionPan, {}, true},
    {L"Масштаб (Z / ПКМ): тяните ЛКМ, ПКМ или Ctrl+колесо", kActionZoom, {}, false},
    {L"3D-курсор (Q): клик синхронизирует все плоскости", kActionCursor3d, {}, false},
    {L"ПАКС (K): узлы, поиск и получение исследований", kActionPacs, {}, true},
    {L"Инструменты (I): модули", kActionTools, {}, false},
    {L"Синхронизация окон (Y): выкл → по плоскости → все", kActionSync, {}, true},
    {L"Экспорт: кадр PNG, серия DICOM, отправка в ПАКС", kActionExport, {}, false},
    {L"Анализ: корегистрация, split чередующихся серий", kActionAnalyze, {}, false},
    {L"Негатив (F11)", kActionInvert, {}, true},
    {L"Поворот и отражение (Ctrl+[ / Ctrl+] / Ctrl+Shift+[ / ])", kActionTransform, {}, false},
    {L"Открыть новое окно вьюера", kActionNewWindow, {}, true},
    {L"Измерение площади (ROI): обведите область ЛКМ", kActionArea, {}, true, true},
    {L"Измерение угла (3 точки): A → вершина B → C", kActionAngle, {}, false, true},
    {L"Стрелка-указатель: тяните ЛКМ от хвоста к острию", kActionArrow, {}, false, true},
    {L"Рисование карандашом: свободный штрих (Esc — выход)", kActionPencil, {}, false, true},
    {L"О приложении (Aegleum 1.4.0)", kActionAbout, {}, true},
    {L"Язык интерфейса: EN / RU", kActionLanguage, {}, false},
};

// t88u: «Негатив» — свой у каждого окна (Pane::invert). Раньше флаг был один
// на всё приложение, и негатив в одном окне инвертировал соседние.
bool paneInvert(int pane) {
  return g_panes[std::clamp(pane, 0, kMaxPanes - 1)].invert;
}

// Негатив активного окна для подсветки кнопки и вкладок без своей раскладки.
bool activePaneInvert() { return paneInvert(g_activePane); }

// Негатив (F11 / кнопка панели): инвертирует только активное окно.
// Отдельное окно 3D MPR больше не трогаем — у него свой F11.
void toggleDisplayInvert() {
  const int pane = std::clamp(g_activePane, 0, kMaxPanes - 1);
  g_panes[pane].invert = !g_panes[pane].invert;
  g_paneDirty[pane] = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

bool panelActionActive(int action) {
  switch (action) {
    case kActionStack:
      return g_state.viewMode == 0 && !g_state.mipMode;
    case kActionAxial:
      return g_state.viewMode == 1;
    case kActionCoronal:
      return g_state.viewMode == 2;
    case kActionSagittal:
      return g_state.viewMode == 3;
    case kActionMip:
      return !g_vol3d.visible && g_state.viewMode == 4;
    case kActionVr:
      return g_vol3d.visible || g_state.viewMode == 5;
    case kActionFusion:
      return g_state.fusionVisible;
    case kActionMap:
      return g_state.map != pet::ColourMap::Gray;
    case kActionLayout:
      return g_layout > 1;
    case kActionRuler:
      return g_tool == kToolRuler || g_tool == kToolRoi || g_tool == kToolVoi ||
             g_tool == kToolThresholdVoi;
    case kActionRoi:
      return g_tool == kToolRoi;
    case kActionVoi:
      return g_tool == kToolVoi;
    case kActionThreshold:
      return g_tool == kToolThresholdVoi;
    case kActionSeries:
      return g_seriesPanel.visible;
    case kActionPan:
      return g_tool == kToolPan;
    case kActionZoom:
      return g_tool == kToolZoom;
    case kActionCursor3d:
      return g_tool == kToolCursor3d;
    case kActionArea:
      return g_tool == kToolArea;
    case kActionAngle:
      return g_tool == kToolAngle;
    case kActionArrow:
      return g_tool == kToolArrow;
    case kActionPencil:
      return g_tool == kToolPencil;
    case kActionPacs:
      return g_pacsPanel.visible;
    case kActionTools:
      return g_toolsPanel.visible;
    case kActionAnalyze:
      return false;
    case kActionInvert:
      return activePaneInvert();
    case kActionTransform: {
      const int p = std::clamp(g_activePane, 0, kMaxPanes - 1);
      return g_panes[p].rotQuarter != 0 || g_panes[p].flipH || g_panes[p].flipV;
    }
    case kActionSync:
      return g_syncMode != 0;
    default:
      return false;
  }
}

// Подпись справа: что сейчас на экране. Собирается из того же состояния, что
// и заголовок окна, но короче.
std::wstring panelStatus() {
  std::wstring text;
  if (g_state.viewMode >= 1 && g_state.viewMode <= 3) {
    text += g_state.viewMode == 1 ? L"аксиальная "
                                  : (g_state.viewMode == 2 ? L"корональная " : L"сагиттальная ");
    text += std::to_wstring(g_state.mprIndex + 1) + L"/" + std::to_wstring(mprSliceCount());
  } else if (g_state.viewMode == 4 || g_state.viewMode == 5) {
    text += g_state.viewMode == 5 ? L"VR" : L"MIP";
    text += g_state.traceDisplay ? L" · GPU" : L" · CPU";
    text += L" · " + std::to_wstring(static_cast<int>(g_state.mipYaw)) + L"°";
    text += L" · ЛКМ поворот";
    if (g_vol3d.visible || g_state.viewMode == 5) {
      // Полный объём: 3D-вкладка / VR — без «слой 12 мм».
      text += L" · полный объём";
    } else if (g_state.viewMode == 4) {
      text += L" · слой " + std::to_wstring(static_cast<int>(g_state.mipSlabMm)) + L" мм";
    } else {
      text += L" · Ctrl+колесо окно";
    }
  } else {
    text += L"срез " + std::to_wstring(g_state.sliceIndex + 1) + L"/" +
            std::to_wstring(g_state.sliceCount);
  }
  text += L" · W " + std::to_wstring(static_cast<int>(g_state.windowWidth)) + L" L " +
          std::to_wstring(static_cast<int>(g_state.windowLevel));
  if (g_state.windowAuto) text += L" авто";
  if (g_state.fusionLoaded) {
    text += g_state.fusionVisible ? L" · ПЭТ" : L" · ПЭТ есть";
    if (suvShown()) {
      text += L" · " + widen(pet::suvNormalizationName(displaySuv().normalization));
    } else if (g_state.suvMode == kSuvRaw) {
      text += L" · ПЭТ сырые";
    } else {
      text += L" · SUV: " + widen(displaySuv().note);
    }
  }
  if (g_layout > 1) text += L" · окон " + std::to_wstring(g_layout);
  if (g_tool != kToolNone) text += L" · " + std::wstring(toolName(g_tool));
  return text;
}

// Пересоздаёт поверхность панели: DIB, DC, шрифт.
bool ensurePanelSurface(int width) {
  if (width <= 0) return false;
  const int uiScale = g_uiScale > 0 ? g_uiScale : 1;
  if (g_state.panelDc && g_state.panelWidth == width && g_state.panelScale == uiScale) return true;

  if (g_state.panelOldBitmap && g_state.panelDc) {
    SelectObject(g_state.panelDc, g_state.panelOldBitmap);
    g_state.panelOldBitmap = nullptr;
  }
  if (g_state.panelBitmap) {
    DeleteObject(g_state.panelBitmap);
    g_state.panelBitmap = nullptr;
  }
  if (!g_state.panelDc) {
    g_state.panelDc = CreateCompatibleDC(nullptr);
    if (!g_state.panelDc) return false;
  }

  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width * uiScale;
  // Отрицательная высота: первая строка DIB — верхняя, как у текстуры.
  info.bmiHeader.biHeight = -kPanelHeight * uiScale;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  g_state.panelBitmap = CreateDIBSection(g_state.panelDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!g_state.panelBitmap || !bits) {
    g_state.panelBitmap = nullptr;
    return false;
  }
  g_state.panelBits = bits;
#ifndef _WIN32
  SetBitmapDeviceScale(g_state.panelBitmap, uiScale);
#endif
  g_state.panelOldBitmap = SelectObject(g_state.panelDc, g_state.panelBitmap);
  g_state.panelWidth = width;
  g_state.panelHeight = kPanelHeight;
  g_state.panelScale = uiScale;

  if (!g_state.panelFont) {
    // Segoe UI есть не везде (wine, урезанные сборки): GDI подставит
    // метрически близкий шрифт сам.
    g_state.panelFont = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                    CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
  }

  // Текстура под панель пересоздаётся вместе с поверхностью.
#ifdef _WIN32
  if (g_state.panelView) {
    g_state.panelView->Release();
    g_state.panelView = nullptr;
  }
  if (g_state.panelTexture) {
    g_state.panelTexture->Release();
    g_state.panelTexture = nullptr;
  }
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(width);
  desc.Height = static_cast<UINT>(kPanelHeight);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (!g_state.device) return false;
  if (FAILED(g_state.device->CreateTexture2D(&desc, nullptr, &g_state.panelTexture))) {
    g_state.panelTexture = nullptr;
    return false;
  }
  D3D11_SHADER_RESOURCE_VIEW_DESC view{};
  view.Format = desc.Format;
  view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  view.Texture2D.MipLevels = 1;
  if (FAILED(g_state.device->CreateShaderResourceView(g_state.panelTexture, &view,
                                                      &g_state.panelView))) {
    g_state.panelView = nullptr;
    return false;
  }
#else
  if (!glrender::allocate(g_state.panelTexture, width * uiScale, kPanelHeight * uiScale,
                          GL_RGBA8, g_state.error)) {
    g_state.panelWidth = 0;
    return false;
  }
#endif
  return true;
}

// Отпечаток состояния: если он не изменился, панель не перерисовывается.
std::wstring panelSignature(int width) {
  std::wstring s = std::to_wstring(width);
  s += L"|" + std::to_wstring(g_state.viewMode);
  // Номер среза (mprIndex/sliceIndex) сюда не входит: он меняет только строку
  // статуса справа, а не кнопки. Статус обновляется отдельно (drawPanelStatus).
  s += L"|" + std::to_wstring(static_cast<int>(g_state.windowWidth / 5.0f));
  s += L"|" + std::to_wstring(static_cast<int>(g_state.windowLevel / 5.0f));
  s += L"|" + std::to_wstring(static_cast<int>(g_state.map));
  s += L"|" + std::to_wstring(activePaneInvert() ? 1 : 0);  // t88u: подсветка «Негатив»
  s += L"|" + std::to_wstring(g_activePane);
  s += L"|" + std::to_wstring(g_state.fusionLoaded ? 1 : 0);
  s += L"|" + std::to_wstring(updateAvailable() ? 1 : 0);  // точка обновления на кнопке «О приложении»
  s += L"|" + std::to_wstring(g_state.fusionVisible ? 1 : 0);
  s += L"|" + std::to_wstring(g_state.traceDisplay ? 1 : 0);
  s += L"|" + std::to_wstring(g_state.windowAuto ? 1 : 0);
  s += L"|" + std::to_wstring(g_state.panelHover);
  s += L"|" + std::to_wstring(g_state.panelPress);
  s += L"|" + std::to_wstring(g_vol3d.visible ? 1 : 0);  // t79u: AX/COR/SAG гаснут в 3D
  s += L"|" + std::to_wstring(static_cast<int>(g_state.mipYaw));
  s += L"|" + std::to_wstring(static_cast<int>(g_state.mipSlabMm * 10.0));
  s += L"|" + std::to_wstring(static_cast<int>(g_state.mipSlabOffsetMm * 10.0));
  s += L"|" + std::to_wstring(static_cast<int>(g_state.vrOpacity * 100.0));
  s += L"|" + std::to_wstring(g_state.fusionDisplay ? 1 : 0);
  s += L"|" + std::to_wstring(g_layout);
  s += L"|" + std::to_wstring(g_activePane);
  s += L"|" + std::to_wstring(static_cast<int>(g_tool));
  s += L"|" + std::to_wstring(g_state.suvMode);
  // Без режима синхронизации панель не перерисовывалась: цвет и цифра
  // оставались от прежнего режима, хотя сам режим уже сменился.
  s += L"|" + std::to_wstring(g_syncMode);
  s += L"|" + std::to_wstring(g_state.suv.available ? 1 : 0);
  s += L"|" + std::to_wstring(g_state.suvLbm.available ? 1 : 0);
  s += L"|" + std::to_wstring(g_toolsPanel.visible ? 1 : 0);
  s += L"|" + std::to_wstring(i18n::isEnglish() ? 1 : 0);
  return s;
}

// --- Всплывающий выбор раскладки

// Иконки — маски прозрачности из набора Lucide (ISC), сгенерированные в
// panel_icons.hpp: по одной на каждое действие панели, порядок = enum
// PanelAction. Цвет подставляется здесь: активная и наведённая кнопки
// получают свой оттенок без второго набора картинок, внешних файлов у exe нет.
static_assert(kPanelIconCount + 2 == kActionCount, "не хватает иконок для панели");
// Поверхность, в которую пишут иконки напрямую: панель инструментов или слой
// оверлея (меню измерений, панель модулей). Раньше каждый пиксель шёл через
// GetPixel/SetPixelV — тысячи медленных вызовов GDI на одну перерисовку.
struct IconSurface {
  const std::uint8_t* bits = nullptr;
  int width = 0;   // физические пиксели
  int height = 0;
  int scale = 1;
};

IconSurface iconSurfaceFor(HDC dc) {
  IconSurface surface;
  const int scale = g_uiScale > 0 ? g_uiScale : 1;
  if (dc && dc == g_state.panelDc && g_state.panelBits) {
    surface.bits = static_cast<const std::uint8_t*>(g_state.panelBits);
    surface.width = g_state.panelWidth * scale;
    surface.height = kPanelHeight * scale;
    surface.scale = scale;
  } else if (dc && dc == g_state.overlayDc && g_state.overlayBits) {
    surface.bits = static_cast<const std::uint8_t*>(g_state.overlayBits);
    surface.width = g_state.overlayWidth * scale;
    surface.height = g_state.overlayHeight * scale;
    surface.scale = scale;
  }
  return surface;
}

inline void blendPixel(HDC dc, int px, int py, int r, int g, int b, int alpha) {
  if (alpha < 8) return;
  if (alpha > 255) alpha = 255;
  const IconSurface surface = iconSurfaceFor(dc);
  if (surface.bits) {
    const int s = surface.scale;
    auto* bits = const_cast<std::uint8_t*>(surface.bits);
    for (int dy = 0; dy < s; ++dy) {
      const int y = py * s + dy;
      if (y < 0 || y >= surface.height) continue;
      for (int dx = 0; dx < s; ++dx) {
        const int x = px * s + dx;
        if (x < 0 || x >= surface.width) continue;
        std::uint8_t* p = bits + (static_cast<std::size_t>(y) * surface.width + x) * 4;
        const int bb = p[0], bgc = p[1], br = p[2];
        const int rest = 255 - alpha;
        p[0] = static_cast<std::uint8_t>((b * alpha + bb * rest + 127) / 255);
        p[1] = static_cast<std::uint8_t>((g * alpha + bgc * rest + 127) / 255);
        p[2] = static_cast<std::uint8_t>((r * alpha + br * rest + 127) / 255);
      }
    }
    return;
  }
  const COLORREF bg = GetPixel(dc, px, py);
  if (bg == CLR_INVALID) return;
  const int br = GetRValue(bg), bgc = GetGValue(bg), bb = GetBValue(bg);
  const int rest = 255 - alpha;
  SetPixelV(dc, px, py,
            RGB((r * alpha + br * rest + 127) / 255,
                (g * alpha + bgc * rest + 127) / 255,
                (b * alpha + bb * rest + 127) / 255));
}

// 4x supersampled anti-aliased custom icons (24x24) for crisp rendering on both Win32 GDI & Linux Cairo.
inline void drawCustomVrCube(HDC dc, int left, int top, bool active, bool disabled) {
  GdiFlush();  // перед прямой записью в биты DIB
  // Isometric 3D cube centered at (12, 12) with 3 harmoniously colored faces:
  // Top: bright cyan (#4DD8FF), Left: cobalt blue (#3B82F6), Right: warm amber (#F59E0B).
  auto ptInTri = [](float px, float py, float ax, float ay, float bx, float by, float cx, float cy) {
    float d1 = (px - bx) * (ay - by) - (ax - bx) * (py - by);
    float d2 = (px - cx) * (by - cy) - (bx - cx) * (py - cy);
    float d3 = (px - ax) * (cy - ay) - (cx - ax) * (py - ay);
    bool hasNeg = (d1 < 0) || (d2 < 0) || (d3 < 0);
    bool hasPos = (d1 > 0) || (d2 > 0) || (d3 > 0);
    return !(hasNeg && hasPos);
  };
  auto ptInQuad = [&](float px, float py, float x0, float y0, float x1, float y1,
                      float x2, float y2, float x3, float y3) {
    return ptInTri(px, py, x0, y0, x1, y1, x2, y2) || ptInTri(px, py, x0, y0, x2, y2, x3, y3);
  };
  auto distSeg = [](float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay;
    float wx = px - ax, wy = py - ay;
    float len2 = vx * vx + vy * vy;
    float t = len2 > 1e-6f ? std::clamp((wx * vx + wy * vy) / len2, 0.0f, 1.0f) : 0.0f;
    float dx = px - (ax + t * vx), dy = py - (ay + t * vy);
    return std::sqrt(dx * dx + dy * dy);
  };
  // Vertices of isometric cube
  const float cx = 12.0f, cy = 12.2f, rx = 8.4f, ry = 4.5f, h = 8.6f;
  const float tx = cx, ty = cy - ry * 2.0f;          // top apex
  const float lx = cx - rx, ly = cy - ry;            // upper-left
  const float rxp = cx + rx, ryp = cy - ry;          // upper-right
  const float mx = cx, my = cy;                      // center
  const float blx = cx - rx, bly = cy - ry + h;      // bottom-left
  const float brx = cx + rx, bry = cy - ry + h;      // bottom-right
  const float bx = cx, by = cy + h;                  // bottom apex

  const float boost = disabled ? 0.45f : 1.0f;
  auto clampC = [&](float v) { return std::clamp(static_cast<int>(v * boost), 0, 255); };
  const int topR = clampC(active ? 130 : 212), topG = clampC(active ? 212 : 220), topB = clampC(active ? 250 : 232);
  const int lftR = clampC(active ? 74  : 146), lftG = clampC(active ? 164 : 158), lftB = clampC(active ? 216 : 176);
  const int rgtR = clampC(active ? 46  : 94),  rgtG = clampC(active ? 110 : 106), rgtB = clampC(active ? 154 : 124);

  for (int y = 0; y < kPanelIconSize; ++y) {
    for (int x = 0; x < kPanelIconSize; ++x) {
      int sumR = 0, sumG = 0, sumB = 0, cov = 0;
      for (int sy = 0; sy < 4; ++sy) {
        for (int sx = 0; sx < 4; ++sx) {
          const float px = x + (sx + 0.5f) * 0.25f;
          const float py = y + (sy + 0.5f) * 0.25f;
          bool inT = ptInQuad(px, py, tx, ty, rxp, ryp, mx, my, lx, ly);
          bool inL = ptInQuad(px, py, lx, ly, mx, my, bx, by, blx, bly);
          bool inR = ptInQuad(px, py, mx, my, rxp, ryp, brx, bry, bx, by);
          if (!inT && !inL && !inR) continue;
          // Crisp bright internal edges
          float dEdge = std::min({distSeg(px, py, lx, ly, mx, my),
                                  distSeg(px, py, rxp, ryp, mx, my),
                                  distSeg(px, py, mx, my, bx, by)});
          int r = inT ? topR : (inL ? lftR : rgtR);
          int g = inT ? topG : (inL ? lftG : rgtG);
          int b = inT ? topB : (inL ? lftB : rgtB);
          if (dEdge < 0.55f) {
            r = std::min(255, r + 55);
            g = std::min(255, g + 55);
            b = std::min(255, b + 55);
          }
          sumR += r; sumG += g; sumB += b; ++cov;
        }
      }
      if (cov > 0) {
        blendPixel(dc, left + x, top + y, sumR / cov, sumG / cov, sumB / cov, (cov * 255 + 8) / 16);
      }
    }
  }
}

inline void drawCustomMprIcon(HDC dc, int left, int top, COLORREF colour) {
  GdiFlush();  // перед прямой записью в биты DIB
  // Classic 3-pane orthogonal MPR icon: large pane on left + two stacked panes on right,
  // with subtle orthogonal crosshair lines in the left pane.
  const int cr = GetRValue(colour), cg = GetGValue(colour), cb = GetBValue(colour);
  auto distRectStroke = [](float px, float py, float x0, float y0, float x1, float y1) {
    float cx = std::clamp(px, x0, x1);
    float cy = std::clamp(py, y0, y1);
    bool inside = px >= x0 && px <= x1 && py >= y0 && py <= y1;
    if (!inside) return std::hypot(px - cx, py - cy);
    return std::min({px - x0, x1 - px, py - y0, y1 - py});
  };
  for (int y = 0; y < kPanelIconSize; ++y) {
    for (int x = 0; x < kPanelIconSize; ++x) {
      int cov = 0;
      for (int sy = 0; sy < 4; ++sy) {
        for (int sx = 0; sx < 4; ++sx) {
          const float px = x + (sx + 0.5f) * 0.25f;
          const float py = y + (sy + 0.5f) * 0.25f;
          // Outer frame [3..21, 3.5..20.5]
          float dOuter = distRectStroke(px, py, 3.0f, 3.5f, 21.0f, 20.5f);
          // Vertical divider at x=13
          float dV = (py >= 3.5f && py <= 20.5f) ? std::fabs(px - 13.0f) : 99.0f;
          // Horizontal divider on right half at y=12
          float dH = (px >= 13.0f && px <= 21.0f) ? std::fabs(py - 12.0f) : 99.0f;
          // Crosshair accent inside left pane [5..11, 6..18]
          float dCrossV = (py >= 6.5f && py <= 17.5f) ? std::fabs(px - 8.0f) : 99.0f;
          float dCrossH = (px >= 5.0f && px <= 11.0f) ? std::fabs(py - 12.0f) : 99.0f;
          if (std::min({dOuter, dV, dH}) <= 0.92f || std::min(dCrossV, dCrossH) <= 0.55f) ++cov;
        }
      }
      if (cov > 0) blendPixel(dc, left + x, top + y, cr, cg, cb, (cov * 255 + 8) / 16);
    }
  }
}

inline void drawCustomCrosshairIcon(HDC dc, int left, int top, COLORREF colour) {
  GdiFlush();  // перед прямой записью в биты DIB
  // Crisp target reticle («прицел»): circle + 4 cardinal ticks + center dot.
  const int cr = GetRValue(colour), cg = GetGValue(colour), cb = GetBValue(colour);
  const float cx = 12.0f, cy = 12.0f, radius = 6.8f;
  for (int y = 0; y < kPanelIconSize; ++y) {
    for (int x = 0; x < kPanelIconSize; ++x) {
      int cov = 0;
      for (int sy = 0; sy < 4; ++sy) {
        for (int sx = 0; sx < 4; ++sx) {
          const float px = x + (sx + 0.5f) * 0.25f;
          const float py = y + (sy + 0.5f) * 0.25f;
          const float dx = px - cx, dy = py - cy;
          const float r = std::hypot(dx, dy);
          bool hit = std::fabs(r - radius) <= 0.90f;                      // ring
          if (r <= 1.35f) hit = true;                                     // center dot
          if (std::fabs(dx) <= 0.85f && std::fabs(dy) >= 3.8f && std::fabs(dy) <= 10.2f) hit = true;
          if (std::fabs(dy) <= 0.85f && std::fabs(dx) >= 3.8f && std::fabs(dx) <= 10.2f) hit = true;
          if (hit) ++cov;
        }
      }
      if (cov > 0) blendPixel(dc, left + x, top + y, cr, cg, cb, (cov * 255 + 8) / 16);
    }
  }
}

inline void drawCustomTransformIcon(HDC dc, int left, int top, COLORREF colour) {
  GdiFlush();
  // Rotate / flip: mirrored triangles under a circular arrow.
  const int cr = GetRValue(colour), cg = GetGValue(colour), cb = GetBValue(colour);
  auto ptInTri = [](float px, float py, float ax, float ay, float bx, float by, float cx, float cy) {
    float d1 = (px - bx) * (ay - by) - (ax - bx) * (py - by);
    float d2 = (px - cx) * (by - cy) - (bx - cx) * (py - cy);
    float d3 = (px - ax) * (cy - ay) - (cx - ax) * (py - ay);
    bool hasNeg = (d1 < 0) || (d2 < 0) || (d3 < 0);
    bool hasPos = (d1 > 0) || (d2 > 0) || (d3 > 0);
    return !(hasNeg && hasPos);
  };
  auto distSeg = [](float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay;
    float wx = px - ax, wy = py - ay;
    float len2 = vx * vx + vy * vy;
    float t = len2 > 1e-6f ? std::clamp((wx * vx + wy * vy) / len2, 0.0f, 1.0f) : 0.0f;
    return std::hypot(px - (ax + t * vx), py - (ay + t * vy));
  };
  const float ax = 10.6f;
  for (int y = 0; y < kPanelIconSize; ++y) {
    for (int x = 0; x < kPanelIconSize; ++x) {
      int cov = 0;
      for (int sy = 0; sy < 4; ++sy) {
        for (int sx = 0; sx < 4; ++sx) {
          const float px = x + (sx + 0.5f) * 0.25f;
          const float py = y + (sy + 0.5f) * 0.25f;
          bool hit = false;
          if (std::fabs(px - ax) <= 0.6f && py >= 10.4f && py <= 20.8f) hit = true;
          if (ptInTri(px, py, 8.6f, 11.6f, 8.6f, 20.2f, 3.0f, 20.2f)) hit = true;
          const float dTri = std::min({distSeg(px, py, 12.6f, 11.6f, 12.6f, 20.2f),
                                       distSeg(px, py, 12.6f, 20.2f, 18.2f, 20.2f),
                                       distSeg(px, py, 18.2f, 20.2f, 12.6f, 11.6f)});
          if (dTri <= 0.7f) hit = true;
          // Circular arrow above: ~240 degrees, open at lower left, arrowhead pointing left.
          const float cx = 10.6f, cy = 6.6f, rad = 4.6f;
          const float dx = px - cx, dy = py - cy;
          const float rr = std::hypot(dx, dy);
          float ang = std::atan2(dy, dx);  // y down
          if (ang < 0) ang += 6.2831853f;
          // keep arc from about 200 deg to 20 deg going the long way through the top (negative y)
          const bool onTop = dy < 1.2f;
          if (std::fabs(rr - rad) <= 0.68f && onTop && !(dx < -1.5f && dy > -0.4f)) hit = true;
          // arrowhead at left end, pointing down
          if (ptInTri(px, py, 2.6f, 6.2f, 7.2f, 4.2f, 6.4f, 9.6f)) hit = true;
          if (hit) ++cov;
        }
      }
      if (cov > 0) blendPixel(dc, left + x, top + y, cr, cg, cb, (cov * 255 + 8) / 16);
    }
  }
}

inline void drawCustomLassoIcon(HDC dc, int left, int top, COLORREF colour) {
  GdiFlush();
  // Lasso: open teardrop loop with a rope tail that curls, not a magnifier.
  const int cr = GetRValue(colour), cg = GetGValue(colour), cb = GetBValue(colour);
  auto distSeg = [](float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay;
    float wx = px - ax, wy = py - ay;
    float len2 = vx * vx + vy * vy;
    float t = len2 > 1e-6f ? std::clamp((wx * vx + wy * vy) / len2, 0.0f, 1.0f) : 0.0f;
    return std::hypot(px - (ax + t * vx), py - (ay + t * vy));
  };
  const float loop[][2] = {
      {11.0f, 3.4f}, {16.8f, 5.2f}, {18.4f, 10.0f}, {15.6f, 14.2f},
      {10.4f, 15.0f}, {6.0f, 12.2f}, {5.6f, 7.2f}, {11.0f, 3.4f}};
  for (int y = 0; y < kPanelIconSize; ++y) {
    for (int x = 0; x < kPanelIconSize; ++x) {
      int cov = 0;
      for (int sy = 0; sy < 4; ++sy) {
        for (int sx = 0; sx < 4; ++sx) {
          const float px = x + (sx + 0.5f) * 0.25f;
          const float py = y + (sy + 0.5f) * 0.25f;
          float best = 1e9f;
          for (int i = 0; i < 7; ++i)
            best = std::min(best, distSeg(px, py, loop[i][0], loop[i][1], loop[i+1][0], loop[i+1][1]));
          bool hit = best <= 0.72f;
          // rope leaves bottom of loop, crosses, and curls to the lower left
          if (distSeg(px, py, 12.4f, 14.6f, 9.2f, 18.4f) <= 0.72f) hit = true;
          if (distSeg(px, py, 9.2f, 18.4f, 4.6f, 19.6f) <= 0.72f) hit = true;
          if (distSeg(px, py, 4.6f, 19.6f, 3.4f, 16.8f) <= 0.72f) hit = true;
          if (hit) ++cov;
        }
      }
      if (cov > 0) blendPixel(dc, left + x, top + y, cr, cg, cb, (cov * 255 + 8) / 16);
    }
  }
}

inline void drawDropdownChevron(HDC dc, int tipX, int tipY, COLORREF colour) {
  GdiFlush();  // перед прямой записью в биты DIB
  // Crisp anti-aliased 7x4 downward chevron (tip at tipX, tipY).
  const int cr = GetRValue(colour), cg = GetGValue(colour), cb = GetBValue(colour);
  static constexpr std::uint8_t kChev[4][7] = {
      {235, 255, 255, 255, 255, 255, 235},
      { 30, 210, 255, 255, 255, 210,  30},
      {  0,  20, 195, 255, 195,  20,   0},
      {  0,   0,  20, 220,  20,   0,   0},
  };
  const int left = tipX - 3;
  const int top = tipY - 3;
  for (int y = 0; y < 4; ++y) {
    for (int x = 0; x < 7; ++x) {
      if (kChev[y][x] > 0) blendPixel(dc, left + x, top + y, cr, cg, cb, kChev[y][x]);
    }
  }
}

inline void drawCustomFusionIcon(HDC dc, int left, int top, bool active, bool disabled) {
  GdiFlush();
  const float boost = disabled ? 0.45f : 1.0f;
  auto cl = [&](int v) { return std::clamp(static_cast<int>(v * boost), 0, 255); };
  // Refined monochrome dual-layer rings (ice-cyan highlight when active)
  const int c1r = cl(active ? 120 : 186), c1g = cl(active ? 204 : 196), c1b = cl(active ? 248 : 212);
  const int c2r = cl(active ? 82  : 138), c2g = cl(active ? 170 : 150), c2b = cl(active ? 222 : 168);
  const int ovr = cl(active ? 168 : 226), ovg = cl(active ? 228 : 234), ovb = cl(active ? 255 : 244);
  for (int y = 0; y < kPanelIconSize; ++y) {
    for (int x = 0; x < kPanelIconSize; ++x) {
      int sr = 0, sg = 0, sb = 0, cov = 0;
      for (int sy = 0; sy < 4; ++sy) {
        for (int sx = 0; sx < 4; ++sx) {
          const float px = x + (sx + 0.5f) * 0.25f;
          const float py = y + (sy + 0.5f) * 0.25f;
          const float d1 = std::hypot(px - 9.0f, py - 12.0f);
          const float d2 = std::hypot(px - 15.0f, py - 12.0f);
          const bool in1 = d1 <= 6.2f;
          const bool in2 = d2 <= 6.2f;
          const bool ring1 = std::fabs(d1 - 5.4f) <= 0.95f;
          const bool ring2 = std::fabs(d2 - 5.4f) <= 0.95f;
          if (in1 && in2) {
            sr += ovr; sg += ovg; sb += ovb; ++cov;
          } else if (ring1) {
            sr += c1r; sg += c1g; sb += c1b; ++cov;
          } else if (ring2) {
            sr += c2r; sg += c2g; sb += c2b; ++cov;
          }
        }
      }
      if (cov > 0) blendPixel(dc, left + x, top + y, sr / cov, sg / cov, sb / cov, (cov * 255 + 8) / 16);
    }
  }
}

inline void drawCustomModulesIcon(HDC dc, int left, int top, bool active, bool disabled) {
  GdiFlush();
  const float boost = disabled ? 0.45f : 1.0f;
  auto cl = [&](int v) { return std::clamp(static_cast<int>(v * boost), 0, 255); };
  // 4 modular rounded tiles: clean monochrome silver-slate + brighter top-right node
  const int nr = cl(active ? 110 : 176), ng = cl(active ? 196 : 186), nb = cl(active ? 242 : 202);
  const int ar = cl(active ? 156 : 224), ag = cl(active ? 224 : 232), ab = cl(active ? 255 : 244);
  auto inRoundBox = [](float px, float py, float x0, float y0, float x1, float y1, float r) {
    const float cx = std::clamp(px, x0 + r, x1 - r);
    const float cy = std::clamp(py, y0 + r, y1 - r);
    return std::hypot(px - cx, py - cy) <= r;
  };
  for (int y = 0; y < kPanelIconSize; ++y) {
    for (int x = 0; x < kPanelIconSize; ++x) {
      int sr = 0, sg = 0, sb = 0, cov = 0;
      for (int sy = 0; sy < 4; ++sy) {
        for (int sx = 0; sx < 4; ++sx) {
          const float px = x + (sx + 0.5f) * 0.25f;
          const float py = y + (sy + 0.5f) * 0.25f;
          const bool tl = inRoundBox(px, py, 4.0f, 4.0f, 10.6f, 10.6f, 1.8f);
          const bool bl = inRoundBox(px, py, 4.0f, 13.4f, 10.6f, 20.0f, 1.8f);
          const bool br = inRoundBox(px, py, 13.4f, 13.4f, 20.0f, 20.0f, 1.8f);
          const bool tr = inRoundBox(px, py, 13.8f, 3.6f, 20.4f, 10.2f, 2.2f);
          if (tr) {
            sr += ar; sg += ag; sb += ab; ++cov;
          } else if (tl || bl || br) {
            const bool hollow =
                inRoundBox(px, py, 5.5f, 5.5f, 9.1f, 9.1f, 0.7f) ||
                inRoundBox(px, py, 5.5f, 14.9f, 9.1f, 18.5f, 0.7f) ||
                inRoundBox(px, py, 14.9f, 14.9f, 18.5f, 18.5f, 0.7f);
            if (!hollow) {
              sr += nr; sg += ng; sb += nb; ++cov;
            }
          }
        }
      }
      if (cov > 0) blendPixel(dc, left + x, top + y, sr / cov, sg / cov, sb / cov, (cov * 255 + 8) / 16);
    }
  }
}

void drawIcon(HDC dc, const RECT& rect, int action, COLORREF colour, bool active = false, bool disabled = false) {
  GdiFlush();  // перед прямой записью в биты DIB
  const int cx = (rect.left + rect.right) / 2;
  const int cy = (rect.top + rect.bottom) / 2;
  const int left = cx - kPanelIconSize / 2;
  const int top = cy - kPanelIconSize / 2;
  if (action == kActionVr) {
    drawCustomVrCube(dc, left, top, active, disabled);
    return;
  }
  if (action == kActionFusion) {
    drawCustomFusionIcon(dc, left, top, active, disabled);
    return;
  }
  if (action == kActionTools) {
    drawCustomModulesIcon(dc, left, top, active, disabled);
    return;
  }
  if (action == kActionMip) {
    drawCustomMprIcon(dc, left, top, colour);
    return;
  }
  if (action == kActionCursor3d) {
    drawCustomCrosshairIcon(dc, left, top, colour);
    return;
  }
  if (action == kActionTransform) {
    drawCustomTransformIcon(dc, left, top, colour);
    return;
  }
  if (action == kActionArea) {
    drawCustomLassoIcon(dc, left, top, colour);
    return;
  }
  // Map enum indices after kActionTransform back to kPanelIconMasks (kActionTransform was inserted after kActionInvert)
  const int maskIdx = (action > kActionTransform) ? (action - 1) : action;
  if (maskIdx < 0 || maskIdx >= kPanelIconCount) return;
  const int red = GetRValue(colour);
  const int green = GetGValue(colour);
  const int blue = GetBValue(colour);
  const std::uint8_t* mask = kPanelIconMasks[maskIdx];
  for (int y = 0; y < kPanelIconSize; ++y) {
    for (int x = 0; x < kPanelIconSize; ++x) {
      const int alpha = mask[y * kPanelIconSize + x];
      if (alpha < 16) continue;
      blendPixel(dc, left + x, top + y, red, green, blue, alpha);
    }
  }
}

// Копия панели инструментов без строки статуса и её параметры.
std::vector<std::uint8_t> g_panelBaseBits;
int g_panelButtonsRight = 0;
std::wstring g_panelStatusDrawn;
int g_panelStatusWidth = 0;

void uploadPanelTexture(int width) {
  if (!g_state.panelTexture || !g_state.panelBits) return;
#ifdef _WIN32
  g_state.context->UpdateSubresource(g_state.panelTexture, 0, nullptr, g_state.panelBits,
                                     static_cast<UINT>(width) * 4, 0);
#else
  const int uiScale = g_uiScale > 0 ? g_uiScale : 1;
  glrender::upload(g_state.panelTexture, width * uiScale, kPanelHeight * uiScale, GL_BGRA,
                   g_state.panelBits, g_state.error);
#endif
}

// Строка статуса справа («срез N/M · W … L …»): фон восстанавливается из
// копии кнопок, затем текст рисуется заново.
void drawPanelStatus(int width) {
  HDC dc = g_state.panelDc;
  if (!dc || !g_state.panelBits) return;
  const int scale = g_uiScale > 0 ? g_uiScale : 1;
  const std::size_t bytes = static_cast<std::size_t>(width) * scale * kPanelHeight * scale * 4;
  if (g_panelBaseBits.size() == bytes) {
    std::memcpy(g_state.panelBits, g_panelBaseBits.data(), bytes);
  }
  HGDIOBJ oldFont = SelectObject(dc, g_state.panelFont ? g_state.panelFont : GetStockObject(DEFAULT_GUI_FONT));
  SetBkMode(dc, TRANSPARENT);
  const std::wstring status =
      (g_state.panelHover >= 0 && g_state.panelHover < kActionCount)
          ? std::wstring(g_panelButtons[g_state.panelHover].label)
          : panelStatus();
  SIZE statusSize{};
  GetTextExtentPoint32W(dc, status.c_str(), static_cast<int>(status.size()), &statusSize);
  const int statusLeft = g_panelButtonsRight + 14;
  if (statusLeft + statusSize.cx + 10 < width) {
    SetTextColor(dc, ui_tokens::kTextSecondary);
    RECT statusRect{statusLeft, 0, width - 14, kPanelHeight};
    DrawTextW(dc, status.c_str(), -1, &statusRect, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
  }
  SelectObject(dc, oldFont);
  GdiFlush();
  g_panelStatusDrawn = status;
  g_panelStatusWidth = width;
}

inline COLORREF panelActionSemanticTint(int action) {
  switch (action) {
    case kActionVr:
    case kActionMip:
      return ui_tokens::kTint3d;
    case kActionRuler:
    case kActionRoi:
    case kActionVoi:
    case kActionThreshold:
    case kActionArea:
    case kActionAngle:
    case kActionArrow:
    case kActionPencil:
      return ui_tokens::kTintMeasure;
    case kActionFusion:
    case kActionMap:
    case kActionAutoWindow:
    case kActionInvert:
    case kActionTransform:
      return ui_tokens::kTintFusion;
    case kActionTools:
    case kActionAnalyze:
      return ui_tokens::kTintModules;
    case kActionOpen:
    case kActionPacs:
    case kActionExport:
    case kActionNewWindow:
      return ui_tokens::kTintNetwork;
    default:
      return ui_tokens::kTintView;
  }
}

void buildPanel(int width) {
  if (!ensurePanelSurface(width)) return;
  HDC dc = g_state.panelDc;

  RECT full{0, 0, width, kPanelHeight};
  HBRUSH background = CreateSolidBrush(ui_tokens::kChromeBg);
  FillRect(dc, &full, background);
  DeleteObject(background);

  // Subtle 1px bottom hairline separating chrome from canvas/tabs.
  RECT edge{0, kPanelHeight - 1, width, kPanelHeight};
  HBRUSH edgeBrush = CreateSolidBrush(ui_tokens::kBorderHairline);
  FillRect(dc, &edge, edgeBrush);
  DeleteObject(edgeBrush);

  HGDIOBJ oldFont = SelectObject(dc, g_state.panelFont);
  SetBkMode(dc, TRANSPARENT);

  // Obsidian Studio grouped rounded pill clusters.
  const int kButton = width < 1380 ? 32 : 34;
  const int kGap = 2;
  const int kClusterPadX = 3;
  const int kClusterGap = 6;
  const int top = (kPanelHeight - 1 - kButton) / 2;

  // First pass: lay out button rects and collect cluster bounds.
  struct ClusterSpan { int left = 0; int right = 0; };
  std::vector<ClusterSpan> clusters;
  int x = 8;
  bool inCluster = false;
  ClusterSpan curSpan{};
  for (int i = 0; i < kActionCount; ++i) {
    PanelButton& button = g_panelButtons[i];
    if (button.hidden) {
      button.rect = RECT{0, 0, 0, 0};
      continue;
    }
    if (button.separatorBefore && inCluster) {
      curSpan.right = x - kGap + kClusterPadX;
      clusters.push_back(curSpan);
      x = curSpan.right + kClusterGap;
      inCluster = false;
    }
    if (!inCluster) {
      curSpan.left = x;
      x += kClusterPadX;
      inCluster = true;
    }
    button.rect = RECT{x, top, x + kButton, top + kButton};
    x = button.rect.right + kGap;
  }
  if (inCluster) {
    curSpan.right = x - kGap + kClusterPadX;
    clusters.push_back(curSpan);
    x = curSpan.right + 4;
  }

  // Draw rounded pill containers for each cluster.
  for (const ClusterSpan& sp : clusters) {
    RECT pill{sp.left, top - 3, sp.right, top + kButton + 3};
    ui_tokens::drawRoundedBox(dc, pill, 8, ui_tokens::kSurfacePill, ui_tokens::kBorderSubtle, 1);
  }

  // Second pass: draw buttons with calm tinted active states and semantic icon accents.
  for (int i = 0; i < kActionCount; ++i) {
    PanelButton& button = g_panelButtons[i];
    if (button.hidden) continue;
    const RECT& rect = button.rect;

    // t79u: в 3D-вкладке AX/COR/SAG выключены — клик ломал 3D-объём.
    const bool disabled = g_vol3d.visible &&
                          (button.action == kActionAxial || button.action == kActionCoronal ||
                           button.action == kActionSagittal);
    const bool active = !disabled && panelActionActive(button.action);
    const bool hovered = !disabled && g_state.panelHover == i;
    const bool pressed = !disabled && g_state.panelPress == i;

    (void)panelActionSemanticTint(button.action);
    COLORREF fill = CLR_INVALID;
    COLORREF ring = CLR_INVALID;
    COLORREF icon = disabled ? ui_tokens::kTextDisabled : ui_tokens::kIconResting;

    if (pressed) {
      fill = active ? ui_tokens::kAccentPressFill : ui_tokens::kSurfacePress;
      ring = ui_tokens::kAccentBright;
      icon = ui_tokens::kTextPrimary;
    } else if (active) {
      fill = ui_tokens::kAccentActiveFill;
      ring = ui_tokens::kAccent;
      icon = ui_tokens::kIconActive;
    } else if (hovered) {
      fill = ui_tokens::kSurfaceHover;
      ring = ui_tokens::kBorderHover;
      icon = ui_tokens::kIconHover;
    }

    if (fill != CLR_INVALID) {
      const int inset = pressed ? 1 : 0;
      RECT br{rect.left + inset, rect.top + inset, rect.right - inset, rect.bottom - inset};
      ui_tokens::drawRoundedBox(dc, br, 6, fill, ring, 1);
    }
    if (button.action == kActionLanguage) {
      // Компактный бейдж текущего языка; клик переключает EN ↔ RU.
      SetTextColor(dc, icon);
      RECT textRect = rect;
      DrawTextW(dc, i18n::isEnglish() ? L"EN" : L"RU", -1, &textRect,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else if (button.action == kActionAxial || button.action == kActionCoronal ||
        button.action == kActionSagittal) {
      // Короткие латинские подписи читаются лучше пиктограмм.
      const wchar_t* label = button.action == kActionAxial ? L"AX"
                            : button.action == kActionCoronal ? L"COR" : L"SAG";
      SetTextColor(dc, icon);
      RECT textRect = rect;
      DrawTextW(dc, label, -1, &textRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
      const bool hasMenu = button.action == kActionOpen || button.action == kActionRuler ||
                           button.action == kActionExport || button.action == kActionTransform;
      RECT iconRect = rect;
      if (hasMenu) {
        iconRect.left -= 3;
        iconRect.right -= 3;
        iconRect.top -= 1;
        iconRect.bottom -= 1;
      }
      drawIcon(dc, iconRect, button.action, icon, active || hovered, disabled);
      if (hasMenu) {
        drawDropdownChevron(dc, rect.right - 7, rect.bottom - 5, icon);
      }
    }
    if (button.action == kActionAbout && updateAvailable()) {
      // Тихая отметка о доступном обновлении: маленькая точка #48B6EE в углу кнопки «О приложении».
      const int d = 7;
      const int dx = rect.right - d - 2;
      const int dy = rect.top + 2;
      HBRUSH dotBrush = CreateSolidBrush(ui_tokens::kAccent);
      HPEN dotPen = CreatePen(PS_SOLID, 1, ui_tokens::kAccent);
      HGDIOBJ oldBrush = SelectObject(dc, dotBrush);
      HGDIOBJ oldPen = SelectObject(dc, dotPen);
      Ellipse(dc, dx, dy, dx + d, dy + d);
      SelectObject(dc, oldBrush);
      SelectObject(dc, oldPen);
      DeleteObject(dotBrush);
      DeleteObject(dotPen);
    }
    if (button.action == kActionSync && g_syncMode != 0) {
      const wchar_t* mode = g_syncMode == 2 ? L"2" : L"1";
      RECT badge{rect.left, rect.top - 1, rect.right - 3, rect.bottom - 2};
      SetTextColor(dc, g_syncMode == 2 ? ui_tokens::kTintMeasure : ui_tokens::kAccentBright);
      DrawTextW(dc, mode, -1, &badge, DT_RIGHT | DT_TOP | DT_SINGLELINE);
    }
  }

  SelectObject(dc, oldFont);
  GdiFlush();
  // Кнопки без строки статуса: при смене среза восстанавливаем эту копию и
  // перерисовываем только статус, не трогая иконки.
  g_panelButtonsRight = x;
  if (g_state.panelBits) {
    const int scale = g_uiScale > 0 ? g_uiScale : 1;
    const std::size_t bytes = static_cast<std::size_t>(width) * scale * kPanelHeight * scale * 4;
    const auto* src = static_cast<const std::uint8_t*>(g_state.panelBits);
    g_panelBaseBits.assign(src, src + bytes);
  } else {
    g_panelBaseBits.clear();
  }
  drawPanelStatus(width);
  uploadPanelTexture(width);
}

void drawPanel(HWND window) {
#ifdef _WIN32
  // panelView создаётся в buildPanel, поэтому проверять его здесь нельзя:
  // иначе панель никогда не построится.
  if (!g_state.panelVertexShader || !g_state.panelShader) return;
#endif
  RECT rect{};
  GetClientRect(window, &rect);
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  if (width <= 0 || height <= kPanelHeight) return;

  const std::wstring signature = panelSignature(width);
  if (signature != g_state.panelSignature) {
    buildPanel(width);
#ifdef _WIN32
    if (!g_state.panelView) return;   // поверхность не создалась
#else
    if (!g_state.panelTexture) return;
#endif
    g_state.panelSignature = signature;
  } else {
    // Кнопки те же, но номер среза в строке статуса мог измениться.
    const std::wstring status =
        (g_state.panelHover >= 0 && g_state.panelHover < kActionCount)
            ? std::wstring(g_panelButtons[g_state.panelHover].label)
            : panelStatus();
    if (status != g_panelStatusDrawn || width != g_panelStatusWidth) {
      drawPanelStatus(width);
      uploadPanelTexture(width);
    }
  }

#ifdef _WIN32
  D3D11_VIEWPORT viewport{};
  viewport.TopLeftX = 0.0f;
  viewport.TopLeftY = 0.0f;
  viewport.Width = static_cast<float>(width);
  viewport.Height = static_cast<float>(kPanelHeight);
  viewport.MaxDepth = 1.0f;
  g_state.context->RSSetViewports(1, &viewport);
  g_state.context->IASetInputLayout(nullptr);
  g_state.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  g_state.context->VSSetShader(g_state.panelVertexShader, nullptr, 0);
  g_state.context->PSSetShader(g_state.panelShader, nullptr, 0);
  g_state.context->PSSetShaderResources(0, 1, &g_state.panelView);
  g_state.context->PSSetSamplers(0, 1, &g_state.sampler);
  if (g_state.overlayBlendState) {
    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    g_state.context->OMSetBlendState(g_state.overlayBlendState, blendFactor, 0xFFFFFFFFu);
  }
  g_state.context->Draw(3, 0);
  if (g_state.overlayBlendState) {
    g_state.context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
  }
#else
  g_state.draw(g_state.surfaceShader, g_state.panelTexture, 0, 0, 0, width, kPanelHeight);
#endif
}

// Нажатие в панели: возвращает true, если клик пришёлся на панель (тогда
// перетаскивание среза начинать не нужно).
bool panelClick(int x, int y, int& action) {
  action = -1;
  if (y < 0 || y >= kPanelHeight) return false;
  POINT point{x, y};
  for (int i = 0; i < kActionCount; ++i) {
    if (PtInRect(&g_panelButtons[i].rect, point)) {
      action = g_panelButtons[i].action;
      return true;
    }
  }
  return true;
}

// Окно по объёму, а не по одному срезу: у MIP на экране максимум вдоль луча,
// и окно среза (или запасные 20000 у ПЭТ) делает проекцию серой кашей.
void applyVolumeWindow() {
  if (g_state.volumeVoxels.empty() && !ensureVolume()) return;
  if (g_state.volumeVoxels.empty()) return;
  const std::size_t count = g_state.volumeVoxels.size();
  const std::size_t step = std::max<std::size_t>(1, count / 200000);
  std::vector<std::int16_t> sample;
  sample.reserve(count / step + 1);
  for (std::size_t i = 0; i < count; i += step) sample.push_back(g_state.volumeVoxels[i]);
  const pet::AutoWindow window = pet::computeAutoWindow(sample.data(), sample.size());
  if (!window.valid) return;
  g_state.windowWidth = std::max(window.width(), 10.0f);
  g_state.windowLevel = window.level();
  g_state.windowAuto = true;
}

void leaveProjection() {
  if (g_state.sliceWindowSaved) {
    g_state.windowWidth = g_state.savedWindowWidth;
    g_state.windowLevel = g_state.savedWindowLevel;
    g_state.sliceWindowSaved = false;
    g_state.windowAuto = false;
  }
  if (g_state.mapSaved) {
    g_state.map = g_state.savedMap;
    g_state.mapSaved = false;
  }
  g_state.mipMode = false;
  g_state.sliceDirty = true;
}

// mode 4 — MIP, 5 — VR. Окно среза запоминается и возвращается при выходе.
void applyVolumeWindow();

void enterProjection(int mode) {
  if (g_state.series.color || g_state.synthetic) return;
  if (!g_state.mipMode) {
    g_state.savedWindowWidth = g_state.windowWidth;
    g_state.savedWindowLevel = g_state.windowLevel;
    g_state.sliceWindowSaved = true;
    g_state.savedMap = g_state.map;
    g_state.mapSaved = true;
    // ПЭТ без карты выглядит как серая тень: клинический MIP — hot iron.
    if (g_state.series.modality == "PT" && g_state.map == pet::ColourMap::Gray) {
      g_state.map = pet::ColourMap::HotIron;
    }
    applyVolumeWindow();
  }
  g_state.viewMode = mode;
  g_state.mipMode = true;
  g_state.sliceDirty = true;
}

// Фьюжн включается/выключается одним местом: при выключении гасим карту и
// цветную текстуру, иначе на Т1 остаётся окрашенный кадр ПЭТ и «ломанный» вид.
void setFusionVisible(bool visible) {
  g_state.fusionVisible = visible;
  if (visible) {
    // t76u: layer==0 («только основа») блокировал fusionWantedHere
    // (paneLayer != 0 && != 2) — фьюжн «включался», но MPR оставался серым
    // без цветного оверлея. Возвращаем авто-слой основа+ПЭТ.
    if (g_activePane >= 0 && g_activePane < kMaxPanes) {
      if (g_panes[g_activePane].layer == 0 || g_panes[g_activePane].layer == 2)
        g_panes[g_activePane].layer = -1;
      g_panes[g_activePane].ignoreFusionMap = false;
    }
    if (g_state.map == pet::ColourMap::Gray) {
      // Фьюжн без карты выглядит серой тенью: включаем выбранную карту, а
      // если была серая — hot iron (как при правом клике по ПЭТ-серии).
      g_state.map = pet::ColourMap::HotIron;
    }
    if (g_activePane >= 0 && g_activePane < kMaxPanes) {
      g_panes[g_activePane].map = g_state.map;
    }
    mpr3d::refreshFusionAppearance();
  }
  if (!visible) {
    g_state.fusionDisplay = false;
    g_state.sliceIsColour = false;
    g_state.map = pet::ColourMap::Gray;
    ++g_frameEpoch;
    mpr3d::refreshFusionAppearance();
  }
  g_state.sliceDirty = true;
  for (int i = 0; i < kMaxPanes; ++i) g_paneDirty[i] = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

// Выпадающие меню верхней панели: открыть (папка/файл/zip), измерения и
// экспорт. Раньше каждая команда висела отдельной иконкой, а теперь —
// один компактный список со стрелкой, как в настольных вьюерах.
enum MenuCommand {
  kMenuOpenFolder = 1001,
  kMenuOpenFile,
  kMenuOpenZip,
  kMenuOpenNifti,
  kMenuMeasureRuler,
  kMenuMeasureRoi,
  kMenuMeasureVoi,
  kMenuMeasureThreshold,
  kMenuMeasureArea,
  kMenuMeasureAngle,
  kMenuMeasureArrow,
  kMenuMeasurePencil,
  kMenuMeasureClear,
  kMenuThresholdPercent,
  kMenuThresholdBw,
  kMenuThresholdLbm,
  kMenuExportPng,
  kMenuExportDicom,
  kMenuExportPacs,
  kMenuExportPacsSeries,
  kMenuExportPacsStudy,
  kMenuExportPacsAll,
  kMenuTransformCcw,
  kMenuTransformCw,
  kMenuTransform180,
  kMenuTransformFlipH,
  kMenuTransformFlipV,
  kMenuTransformReset,
  kMenuCoregister,
  kMenuCoregReset,
  kMenuCoregSubtract,
  kMenuSplitInterleaved,
  kMenuAddFolder,
  kMenuAddZip
};

struct UiMenuItem {
  std::wstring label;
  int command = 0;
  RECT rect{};
};

struct UiMenu {
  bool visible = false;
  int kind = 0;   // 1 — открыть, 2 — измерения, 3 — экспорт
  int hover = -1;
  RECT bounds{};
  std::vector<UiMenuItem> items;
};

UiMenu g_uiMenu;

void openUiMenu(int kind);
void setMeasurementTool(MeasureTool tool);
void cycleSuvMode();
RECT g_suvChipRect{0, 0, 0, 0};
// Плашка порога карты на изображении: видимые кнопки «порог −/+», «верх −/+».
RECT g_mapChipRect{0, 0, 0, 0};
RECT g_mapThrMinusRect{0, 0, 0, 0};
RECT g_mapThrPlusRect{0, 0, 0, 0};
RECT g_mapUpperMinusRect{0, 0, 0, 0};
RECT g_mapUpperPlusRect{0, 0, 0, 0};
void executeMenuCommand(int command);

void openUiMenu(int kind) {
  UiMenu& menu = g_uiMenu;
  if (menu.visible && menu.kind == kind) {
    menu.visible = false;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    return;
  }
  menu = UiMenu{};
  menu.kind = kind;
  const int action = kind == 1   ? kActionOpen
                     : kind == 2 ? kActionRuler
                     : kind == 4 ? kActionAnalyze
                     : kind == 5 ? kActionTransform
                                 : kActionExport;
  RECT anchor{8, 0, 300, kPanelHeight};
  for (int i = 0; i < kActionCount; ++i) {
    if (g_panelButtons[i].action == action && !g_panelButtons[i].hidden) {
      anchor = g_panelButtons[i].rect;
      break;
    }
  }
  if (kind == 1) {
    menu.items = {{L"Открыть папку с исследованием…", kMenuOpenFolder, {}},
                  {L"Открыть файл DICOM…", kMenuOpenFile, {}},
                  {L"Открыть NIfTI (.nii/.nii.gz)…", kMenuOpenNifti, {}},
                  {L"Открыть архив ZIP…", kMenuOpenZip, {}},
                  {L"Добавить папку к текущему…", kMenuAddFolder, {}},
                  {L"Добавить ZIP к текущему…", kMenuAddZip, {}}};
  } else if (kind == 2) {
    menu.items = {{L"Линейка", kMenuMeasureRuler, {}},
                  {L"ROI: эллипс или прямоугольник", kMenuMeasureRoi, {}},
                  {L"VOI: сфера", kMenuMeasureVoi, {}},
                  {L"Пороговый VOI (куб + порог)", kMenuMeasureThreshold, {}},
                  {L"Площадь (ROI)", kMenuMeasureArea, {}},
                  {L"Угол (3 точки)", kMenuMeasureAngle, {}},
                  {L"Стрелка-указатель", kMenuMeasureArrow, {}},
                  {L"Карандаш", kMenuMeasurePencil, {}},
                  {L"Стереть измерения панели", kMenuMeasureClear, {}}};
  } else if (kind == 4) {
    menu.items = {{L"Сравнение и вычитание…", kMenuCoregister, {}},
                  {L"Вычитание (А − Б)…", kMenuCoregSubtract, {}},
                  {L"Сбросить корегистрацию", kMenuCoregReset, {}},
                  {L"Split: разделить чередующуюся серию", kMenuSplitInterleaved, {}}};
  } else if (kind == 5) {
    menu.items = {{L"Повернуть 90° против часовой   Ctrl+[", kMenuTransformCcw, {}},
                  {L"Повернуть 90° по часовой       Ctrl+]", kMenuTransformCw, {}},
                  {L"Повернуть 180°", kMenuTransform180, {}},
                  {L"Отразить по горизонтали        Ctrl+Shift+[", kMenuTransformFlipH, {}},
                  {L"Отразить по вертикали          Ctrl+Shift+]", kMenuTransformFlipV, {}},
                  {L"Сбросить трансформации         Ctrl+Shift+\\", kMenuTransformReset, {}}};
  } else {
    menu.items = {{L"Экспорт кадра в PNG…", kMenuExportPng, {}},
                  {L"Экспорт серии в папку DICOM…", kMenuExportDicom, {}},
                  {L"Отправить текущую серию в PACS…", kMenuExportPacsSeries, {}},
                  {L"Отправить исследование пациента в PACS…", kMenuExportPacsStudy, {}},
                  {L"Отправить все открытые исследования в PACS…", kMenuExportPacsAll, {}}};
  }
  RECT client{};
  GetClientRect(g_state.window, &client);
  const int width = client.right - client.left;
  if (kind == 2) {
    // Окно измерений — ряд квадратных иконок без подписей: подпись
    // всплывает рядом при наведении (см. drawUiMenu).
    const int cell = 38;
    const int gap = 4;
    const int pad = 6;
    const int count = static_cast<int>(menu.items.size());
    const int boxWidth = count * cell + std::max(count - 1, 0) * gap + 2 * pad;
    const int boxHeight = cell + 2 * pad;
    const int left = std::clamp(static_cast<int>(anchor.left), 6,
                                std::max(width - boxWidth - 6, 6));
    const int top = kPanelHeight - 1;
    menu.bounds = RECT{left, top, left + boxWidth, top + boxHeight};
    for (int i = 0; i < count; ++i) {
      const int x = menu.bounds.left + pad + i * (cell + gap);
      menu.items[static_cast<std::size_t>(i)].rect =
          RECT{x, menu.bounds.top + pad, x + cell, menu.bounds.top + pad + cell};
    }
  } else {
    const int menuWidth = (kind == 4 || kind == 5 || kind == 3) ? 385 : 340;
    const int itemHeight = 30;
    const int height = static_cast<int>(menu.items.size()) * itemHeight + 8;
    const int left = std::clamp(static_cast<int>(anchor.left), 6, std::max(width - menuWidth - 6, 6));
    const int top = kPanelHeight - 1;
    menu.bounds = RECT{left, top, left + menuWidth, top + height};
    for (std::size_t i = 0; i < menu.items.size(); ++i) {
      menu.items[i].rect = RECT{menu.bounds.left + 4,
                                menu.bounds.top + 4 + static_cast<int>(i) * itemHeight,
                                menu.bounds.right - 4,
                                menu.bounds.top + 4 + static_cast<int>(i + 1) * itemHeight};
    }
  }
  menu.visible = true;
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}


void fusePetOntoPane(int index, int pane);
void syncNewPaneToReference(int targetPane, int refPane);

// Перетаскивание серии из списка в конкретное окно: загружаем только её и
// только в эту панель. Раскладка, ориентация, pan/zoom и содержимое остальных
// окон не меняются; фьюжн не навязывается (layer = 0 — только основа).
void applySeriesToPane(int index, int pane) {
  if (index < 0 || index >= static_cast<int>(g_seriesPanel.records.size()) ||
      pane < 0 || pane >= g_layout) return;
  const pet::SeriesRecord& record = g_seriesPanel.records[static_cast<std::size_t>(index)];
  // Любая серия, положенная в окно, открывается в нём самом.
  // Наложение ПЭТ — отдельное действие, правый клик по серии.
  const std::wstring root = widen(g_seriesPanel.root);
  const bool niftiRec = record.modality == "NIfTI" || pathLooksLikeNiftiW(widen(record.firstPath));
  std::string error;
  pet::DicomSeries fresh;
  std::vector<std::int16_t> freshVoxels;
  pet::NiftiVolume niftiSource;
  if (niftiRec) {
    const std::string niftiPath = record.files.empty() ? record.firstPath : record.files.front();
    pet::NiftiViewerVolume packed;
    if (!pet::loadNiftiFile(niftiPath, niftiSource, error)) {
      showWarning(g_state.window, "NIfTI: " + error, L"Aegleum: серия");
      return;
    }
    if (!pet::niftiToViewerVolume(niftiSource, niftiPath, packed, error)) {
      showWarning(g_state.window, "NIfTI: " + error, L"Aegleum: серия");
      return;
    }
    fresh = std::move(packed.series);
    freshVoxels = std::move(packed.voxels);
  } else if (!pet::scanDicom(narrow(root), fresh, error, {}, scanUidForRecord(record.uid),
                             &record.files)) {
    showWarning(g_state.window, error, L"Aegleum: серия");
    return;
  }
  if (fresh.slices.empty()) {
    showWarning(g_state.window, "в выбранной серии нет срезов", L"Aegleum: серия");
    return;
  }
  // Если серия этой панели сейчас «активна» в g_state, сначала вернём общую.
  // Фьюжн паркуем вместе с серией: без swapPaneFusion в g_state оставался
  // фьюжн прежней серии и после подстановки новой серии мог всплыть в ней.
  if (g_activeSeriesPane == pane) {
    swapPaneSeries(pane);
    swapPaneFusion(pane);
    g_activeSeriesPane = -1;
  }
  PaneSeries& slot = g_paneSeries[pane];
  releaseVolumeTextures(slot);
  slot = PaneSeries{};
  slot.loaded = true;
  slot.uid = record.uid;
  slot.series = std::move(fresh);
  slot.sliceCount = static_cast<int>(slot.series.slices.size());
  if (niftiRec) {
    slot.series.seriesInstanceUid = record.uid;
    slot.series.studyInstanceUid = record.uid;
    // NIfTI в панели: объём и 4D-кадр живут в слоте, а не в g_state —
    // иначе DICOM в соседнем окне рисовался бы из чужого объёма.
    slot.memoryVolume = true;
    slot.volumeVoxels = std::move(freshVoxels);
    slot.volumeWidth = slot.series.width;
    slot.volumeHeight = slot.series.height;
    slot.volumeDepth = slot.sliceCount;
    slot.niftiSource = std::move(niftiSource);
    slot.niftiSource.activeFrame = 0;
    slot.niftiSourcePath = record.files.empty() ? record.firstPath : record.files.front();
    slot.niftiFrame = 0;
  }
  slot.title = widen(slot.series.description.empty() ? slot.series.modality
                                                     : slot.series.description);
  if (niftiRec && slot.niftiSource.frames > 1) {
    slot.title += L" [";
    slot.title += std::to_wstring(slot.niftiSource.frames);
    slot.title += L" кадров]";
  }
  // t87u: новая серия открывается в родном стеке (viewMode=0), а не в
  // сагиттале/коронале на крайнем срезе 0 от предыдущего ПЭТ.
  g_panes[pane].viewMode = 0;
  g_panes[pane].mipMode = false;
  g_panes[pane].sliceIndex = slot.sliceCount / 2;
  g_panes[pane].mprIndex = 0;
  // Замена серии в окне снимает фьюжн и карту наложения только в ЭТОМ окне.
  g_panes[pane].layer = 0;
  g_panes[pane].ignoreFusionMap = true;
  g_panes[pane].map = pet::ColourMap::Gray;
  g_panes[pane].invert = false;
  g_paneFusion[pane] = PaneFusion{};  // не наследовать чужой ПЭТ-фьюжн
  g_state.fusionDisplay = false;
  g_state.sliceIsColour = false;
  // Серия в этом окне заменилась — протяжка ручки порогового VOI по ней
  // недействительна (сетка в g_handle от прежней серии).
  if (g_handle.active && g_handle.pane == pane) g_handle = ThresholdHandleDrag{};
  // Свой масштаб и сдвиг у новой серии: иначе pan/zoom, синхронно разнесённый
  // по пустым окнам при протяжке, обрезал свежую картинку (третье окно с Т1
  // из другого исследования открывалось «обрезанным»).
  g_panes[pane].panX = 0.0f;
  g_panes[pane].panY = 0.0f;
  g_panes[pane].zoom = 1.0f;
  const int prevActivePane = g_activePane;
  g_paneDirty[pane] = true;
  activatePane(pane);
  activatePaneSeries(pane);
  // Если панель уже активна, activatePane() не звал restorePaneView(): в
  // g_state оставались старые sliceIndex/pan/zoom прежней серии. На следующем
  // кадре storePane() затирал ими новые значения — срез нового ПЭТ (414 ср.)
  // искался по номеру от старой Т1 (837 ср.) и панель продолжала показывать
  // старую картинку («вместо ПЭТ появляется Т1»), а унаследованный зум резал
  // кадр. Синхронизируем вид с только что загруженной серией.
  restorePaneView(pane);
  g_seriesPanel.selected = index;
  setWindowLevelFromSeries();
  syncNewPaneToReference(pane, prevActivePane);
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}


// Ctrl+клик: серия открывается в новом пустом окне и не трогает остальные.
void openSeriesInNewPane(int index) {
  if (index < 0 || index >= static_cast<int>(g_seriesPanel.records.size())) return;
  int target = -1;
  for (int i = 0; i < g_layout; ++i) {
    if (g_panes[i].layer == 2) { target = i; break; }
  }
  if (target < 0) {
    if (g_layout >= kMaxPanes) {
      target = g_activePane;
    } else {
      const int next = g_layout + 1;
      int rows = 1, cols = next;
      if (next <= 3) { rows = 1; cols = next; }
      else if (next <= 6) { rows = 2; cols = 3; }
      else { rows = 3; cols = 3; }
      const int before = g_layout;
      setLayout(rows, cols);
      target = before;
      if (target >= g_layout) target = g_layout - 1;
      g_panes[target].layer = 2;
    }
  }
  applySeriesToPane(index, target);
}

// Пресеты окна КТ на клавишах 3–7 (значения как в RadiAnt: CT Angio 300/600,
// CT Chest 40/400, мозг 40/80, брюшная полость 60/400, лёгкие −400/1500).
struct CtWindowPreset {
  int key;
  const wchar_t* name;
  float width;
  float level;
};
constexpr CtWindowPreset kCtWindowPresets[] = {
    // key — код клавиши из WM_KEYDOWN (VK_3…VK_7 == '3'…'7'), не цифра.
    {'3', L"Ангио", 600.0f, 300.0f},
    {'4', L"Кости", 2000.0f, 400.0f},
    {'5', L"Мозг", 80.0f, 40.0f},
    {'6', L"Брюшная полость", 400.0f, 60.0f},
    {'7', L"Лёгкие", 1500.0f, -400.0f},
};
// Возвращает true, если клавиша была пресетом (тогда её не обрабатываем как
// что-то ещё).
// Авто-окно серии по объёму: опора для пресетов там, где значения не в HU.
bool seriesVolumeAutoWindow(float& width, float& level) {
  if (g_state.volumeVoxels.empty() && !ensureVolume()) return false;
  if (g_state.volumeVoxels.empty()) return false;
  const std::size_t count = g_state.volumeVoxels.size();
  const std::size_t step = std::max<std::size_t>(1, count / 200000);
  std::vector<std::int16_t> sample;
  sample.reserve(count / step + 1);
  for (std::size_t i = 0; i < count; i += step) sample.push_back(g_state.volumeVoxels[i]);
  const pet::AutoWindow window = pet::computeAutoWindow(sample.data(), sample.size());
  if (!window.valid) return false;
  width = std::max(window.width(), 10.0f);
  level = window.level();
  return true;
}

bool applyCtWindowPreset(int key) {
  for (const CtWindowPreset& preset : kCtWindowPresets) {
    if (preset.key != key) continue;
    if (g_state.series.color) return false;
    if (g_state.series.modality == "PT" || g_state.series.modality == "MR") {
      // У ПЭТ и МР значения не в HU, поэтому пресет переносим на шкалу серии
      // относительно её авто-окна: ширина — доля авто-ширины (за опорную
      // взята ширина «Средостения» 400), уровень — сдвиг от центра авто-окна
      // в тех же долях. Так «Мозг» сужает окно, «Ангио» расширяет и поднимает.
      float autoWidth = 0.0f, autoLevel = 0.0f;
      if (!seriesVolumeAutoWindow(autoWidth, autoLevel)) return false;
      const float scale = autoWidth / 400.0f;
      g_state.windowWidth = std::max(10.0f, preset.width * scale);
      g_state.windowLevel = autoLevel + (preset.level - 40.0f) * scale;
    } else {
      g_state.windowWidth = preset.width;
      g_state.windowLevel = preset.level;
    }
    g_state.windowAuto = false;
    g_state.sliceDirty = true;
    for (int i = 0; i < kMaxPanes; ++i) g_paneDirty[i] = true;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  return false;
}

void setMeasurementTool(MeasureTool tool) {
  g_tool = g_tool == tool ? kToolNone : tool;
  g_toolDragging = false;
  g_angleDraftActive = false;
  g_draft = Annotation{};
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

// NIfTI как основная серия держит значения в сжатой int16-шкале (см.
// niftiToViewerVolume): точное соответствие — series.rescaleSlope/Intercept
// (значение = stored * rescaleSlope + rescaleIntercept). Для DICOM-серий
// функция ничего не меняет — там пиксели уже в своих единицах.
pet::MeasurementStats niftiValueUnits(const pet::MeasurementStats& stats) {
  if (!stats.valid || g_state.series.modality != "NIfTI") return stats;
  const double slope = g_state.series.rescaleSlope;
  const double intercept = g_state.series.rescaleIntercept;
  if (slope == 1.0 && intercept == 0.0) return stats;
  pet::MeasurementStats out = stats;
  out.mean = stats.mean * slope + intercept;
  out.min = stats.min * slope + intercept;
  out.max = stats.max * slope + intercept;
  out.sd = stats.sd * std::fabs(slope);
  out.histogram.low = stats.histogram.low * slope + intercept;
  out.histogram.high = stats.histogram.high * slope + intercept;
  return out;
}

// Текст измерения из сохранённых значений в текущей шкале. Переключение
// SUVbw/SUVlbm/сырые должно менять цифры у всех измерений, а не только у
// порогового VOI, поэтому текст собирается здесь, а не один раз при протяжке.
std::wstring measurementText(const Annotation& a) {
  if (a.statsKind == 1 && a.stats.valid && suvShown()) {
    const pet::MeasurementStats suv = pet::toSuv(a.stats, displaySuv());
    const std::wstring head = widen(pet::suvNormalizationName(displaySuv().normalization));
    std::wstring line = (a.statsExtent == 1 ? L"ПЭТ " : L"") + head + L" ср " +
                        fmtNumber(suv.mean, 2) + L" · макс " + fmtNumber(suv.max, 2);
    if (a.statsExtent == 2) {
      if (a.peakRaw > 0.0) line += L" · пик " + fmtNumber(a.peakRaw * displaySuv().factor, 2);
      line += L" · V " + fmtNumber(a.stats.extent / 1000.0, 1) + L" см³";
    } else {
      line += L" · SD " + fmtNumber(suv.sd, 2) + L" · " + fmtNumber(a.stats.extent, 0) + L" мм²";
    }
    return line;
  }
  if (a.statsKind == 1 && a.stats.valid) {
    std::wstring line = L"ПЭТ ср " + fmtNumber(a.stats.mean, 1) + L" · макс " +
                        fmtNumber(a.stats.max, 0);
    if (a.statsExtent == 2) {
      line += L" · V " + fmtNumber(a.stats.extent / 1000.0, 1) + L" см³";
    } else {
      line += L" · SD " + fmtNumber(a.stats.sd, 1) + L" · " +
              fmtNumber(a.stats.extent, 0) + L" мм²";
    }
    return line;
  }
  if (a.statsKind == 2 && a.stats.valid) {
    std::wstring line = L"ср " + fmtNumber(a.stats.mean, 1) + L" · макс " +
                        fmtNumber(a.stats.max, 0);
    if (a.statsExtent == 2) {
      line += L" · SD " + fmtNumber(a.stats.sd, 1) + L" · V " +
              fmtNumber(a.stats.extent / 1000.0, 1) + L" см³";
    } else {
      line += L" · SD " + fmtNumber(a.stats.sd, 1) + L" · " +
              fmtNumber(a.stats.extent, 0) + L" мм²";
    }
    return line;
  }
  return a.text;
}

void refreshAllAnnotationTexts() {
  for (Annotation& a : g_annotations) {
    if (a.tool == kToolRuler || a.tool == kToolThresholdVoi) continue;
    a.text = measurementText(a);
    if (a.statsKind == 1 && a.stats.valid && suvShown()) {
      a.histogram = pet::toSuv(a.stats, displaySuv()).histogram;
      const std::wstring prefix = a.statsExtent == 2 ? L"VOI · ПЭТ " : L"ROI · ПЭТ ";
      a.histogramTitle = prefix + widen(pet::suvNormalizationName(displaySuv().normalization));
    } else if (a.statsKind == 1 && a.stats.valid) {
      a.histogram = a.stats.histogram;
      a.histogramTitle = a.statsExtent == 2 ? L"VOI · ПЭТ значения" : L"ROI · ПЭТ значения";
    } else if (a.statsKind != 0) {
      a.histogram = a.stats.histogram;
    }
  }
}

void cycleSuvMode() {
  // Переключать шкалу SUV можно только в окне, связанном с ПЭТ: иначе U в
  // соседнем окне с МРТ молча менял цифры другого окна.
  if (!paneShowsPet(g_activePane)) return;
  // Сырые значения нужны, когда в DICOM нет веса, роста или дозы:
  // тогда переключатель только объясняет, почему SUV не считается.
  // Недоступный вариант пропускаем, иначе U молча уводит в пустоту.
  if (!g_state.suv.available && !g_state.suvLbm.available) {
    if (g_state.fusionLoaded) {
      showWarning(g_state.window, displaySuv().note, L"Aegleum: SUV");
    }
    return;
  }
  int next = g_state.suvMode;
  for (int step = 0; step < 3; ++step) {
    next = (next + 1) % 3;
    if (next == kSuvRaw) break;
    const pet::SuvCalibration& candidate = next == kSuvLbm ? g_state.suvLbm : g_state.suv;
    if (candidate.available) break;
  }
  setSuvMode(next);
}

// Кнопка «Открыть новое окно вьюера»: новый пустой экземпляр этого же exe
// без аргументов (отдельный процесс, текущее окно не трогается).
void openNewViewerWindow() {
#ifndef _WIN32
  if (!linuxLaunchViewer({}))
    showWarning(g_state.window, "не удалось открыть новое окно вьюера", L"Aegleum");
#else
  wchar_t module[32768] = {0};
  if (GetModuleFileNameW(nullptr, module, 32768) == 0) {
    showWarning(g_state.window, "не удалось открыть новое окно вьюера", L"Aegleum");
    return;
  }
  std::wstring command = L"\"" + std::wstring(module) + L"\"";  // путь в кавычках (пробелы/кириллица)
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION info{};
  std::vector<wchar_t> cmdline(command.begin(), command.end());
  cmdline.push_back(0);
  if (!CreateProcessW(module, cmdline.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                      &startup, &info)) {
    showWarning(g_state.window, "не удалось открыть новое окно вьюера", L"Aegleum");
    return;
  }
  if (info.hThread) CloseHandle(info.hThread);
  if (info.hProcess) CloseHandle(info.hProcess);
#endif
}

void performAction(int action) {
  // Выбор режима просмотра — это выбор другого инструмента. Без сброса
  // g_tool клик по кадру после «листать срезы» продолжал тянуть пороговый
  // VOI: пользователю приходилось сначала «отжать» его кнопку.
  if (action == kActionStack || action == kActionAxial || action == kActionCoronal ||
      action == kActionSagittal || action == kActionMip || action == kActionVr) {
    g_tool = kToolNone;
    g_toolDragging = false;
    g_angleDraftActive = false;
    g_draft = Annotation{};
    // Кэш кадра belongs прежнему режиму: без этого MIP→Axial показывал
    // «скукоженную» серию — старый кадр под новым масштабом оверлея.
    g_state.sliceDirty = true;
  }
  switch (action) {
    case kActionStack:
      // Поставил VOI и нажал «листать срезы»: не возвращаем T1 в исходный
      // стек, а только отжимаем инструмент. Возврат к стеку — повторный клик.
      if (g_tool != kToolNone || g_state.viewMode >= 1 && g_state.viewMode <= 3) {
        g_state.sliceDirty = true;
        break;
      }
      leaveProjection();
      g_state.viewMode = 0;
      g_state.sliceDirty = true;
      syncModuleSideBySideView();
      break;
    case kActionAxial:
    case kActionCoronal:
    case kActionSagittal:
      if (g_vol3d.visible) break;  // t79u
      if (g_state.series.color || g_state.synthetic) break;
      leaveProjection();
      g_state.viewMode = action - kActionAxial + 1;
      g_state.mprIndex = mprSliceCount() / 2;
      g_state.mprCenterPending = true;
      g_state.sliceDirty = true;
      syncModuleSideBySideView();
      break;
    case kActionMip:
      mpr3d::open(g_state.window);
      break;
    case kActionVr:
      openVol3dWorkspace();
      break;
    case kActionFusion:
      if (g_state.fusionLoaded) {
        setFusionVisible(!g_state.fusionVisible);
        break;
      }
      if (!g_state.series.color) {
        const std::wstring path = openDialog(g_state.window);
        if (!path.empty()) {
          std::string fusionError;
          if (loadFusionSeries(path, fusionError)) {
            g_state.fusionVisible = true;
            g_state.sliceDirty = true;
          } else {
            showWarning(g_state.window, fusionError, L"Aegleum: фьюжн");
          }
        }
      }
      break;
    case kActionMap:
      g_state.map = pet::nextColourMap(g_state.map);
      if (g_activePane >= 0 && g_activePane < kMaxPanes) {
        g_panes[g_activePane].ignoreFusionMap = false;
        g_panes[g_activePane].map = g_state.map;
        g_paneDirty[g_activePane] = true;
      }
      g_state.sliceDirty = true;
      mpr3d::refreshFusionAppearance();
      break;
    case kActionAutoWindow:
      applyAutoWindow();
      break;
    case kActionLayout:
      toggleLayoutPopup();
      break;
    case kActionRuler:
      openUiMenu(2);
      break;
    case kActionThreshold:
      setMeasurementTool(kToolThresholdVoi);
      break;
    case kActionClear:
      g_selectedAnnotation = -1;
      { std::vector<int> droppedThresholds;
      for (const Annotation& a : g_annotations) {
        if (a.pane == g_activePane && a.tool == kToolThresholdVoi) droppedThresholds.push_back(a.thresholdId);
      }
      g_annotations.erase(std::remove_if(g_annotations.begin(), g_annotations.end(),
                                         [](const Annotation& a) {
                                           return a.pane == g_activePane;
                                         }),
                          g_annotations.end());
      for (int id : droppedThresholds) dropThresholdId(id);
      if (std::none_of(g_annotations.begin(), g_annotations.end(), [](const Annotation& a) {
            return a.tool == kToolThresholdVoi;
          })) {
        clearThresholdBank();
      }
      }
      g_state.sliceDirty = true;
      break;
    case kActionSeries:
      toggleSeriesPanel();
      break;
    case kActionPan:
      g_tool = g_tool == kToolPan ? kToolNone : kToolPan;
      g_state.sliceDirty = true;
      break;
    case kActionZoom:
      g_tool = g_tool == kToolZoom ? kToolNone : kToolZoom;
      g_state.sliceDirty = true;
      break;
    case kActionCursor3d:
      g_tool = g_tool == kToolCursor3d ? kToolNone : kToolCursor3d;
      g_state.sliceDirty = true;
      break;
    case kActionPacs:
      g_toolsPanel.visible = false;
      g_pacsPanel.visible = false;
      pacs_dialog::open(g_state.window);
      break;
    case kActionTools:
      if (!g_toolsPanel.visible) g_pacsPanel.visible = false;
      toggleToolsPanel();
      break;
    case kActionAnalyze:
      openUiMenu(4);
      break;
    case kActionInvert:
      toggleDisplayInvert();
      break;
    case kActionTransform:
      openUiMenu(5);
      break;
    case kActionNewWindow:
      openNewViewerWindow();
      break;
    case kActionArea:
      setMeasurementTool(kToolArea);
      break;
    case kActionAngle:
      setMeasurementTool(kToolAngle);
      break;
    case kActionArrow:
      setMeasurementTool(kToolArrow);
      break;
    case kActionPencil:
      setMeasurementTool(kToolPencil);
      break;
    case kActionAbout:
      ::showAboutDialog(g_state.window);
      break;
    case kActionLanguage:
      i18n::toggle();
      i18n_hooks::retranslateAllWindows();
      g_state.panelSignature.clear();
      g_panelStatusDrawn.clear();
      if (g_state.window) {
        InvalidateRect(g_state.window, nullptr, FALSE);
      }
      break;
    case kActionSync:
      g_syncMode = (g_syncMode + 1) % 3;
      if (g_syncMode != 0) {
        captureSyncAnchors();
      } else {
        clearSyncAnchors();
      }
      // Активное окно остаётся как есть, остальные подтягиваются к нему.
      applyPanZoom(g_state.panX, g_state.panY, g_state.imageZoom);
      break;
    case kActionExport:
      openUiMenu(3);
      break;
    case kActionRoi:
    case kActionVoi:
      // Эти команды доступны из меню измерений, отдельные кнопки скрыты.
      executeMenuCommand(action == kActionRoi ? kMenuMeasureRoi : kMenuMeasureVoi);
      break;
    case kActionOpen: {
      openUiMenu(1);
      break;
    }
    default:
      break;
  }
}

// Пропорции и тип кадра для одной панели. Одна и та же логика нужна и для
// вывода, и для перевода координат мыши в пиксели изображения при измерениях.
struct PaneScale {
  float scaleX = 1.0f;
  float scaleY = 1.0f;
  float panX = 0.0f;    // доли ширины/высоты панели
  float panY = 0.0f;
  int viewWidth = 0;
  int viewHeight = 0;
  bool trace = false;
  bool colourPlane = false;
  bool mpr = false;
};

PaneScale paneScaleFor(const RECT& paneRect) {
  PaneScale result;
  const float width = static_cast<float>(std::max<LONG>(paneRect.right - paneRect.left, 1));
  const float height = static_cast<float>(std::max<LONG>(paneRect.bottom - paneRect.top, 1));
  result.trace = g_state.traceDisplay && g_state.traceTexture;
  // При фьюжне реформат считается на процессоре и лежит в цветной текстуре:
  // её размеры другие, поэтому пропорции берём из неё, а не из mprView.
  result.colourPlane = !result.trace && g_state.fusionDisplay && g_state.sliceIsColour;
  result.mpr = !result.trace && !result.colourPlane && g_state.viewMode >= 1 &&
               g_state.viewMode <= 3 && g_state.mprWidth > 0 && g_state.mprHeight > 0;
  result.viewWidth = result.trace ? g_state.traceWidth
                                  : (result.mpr ? g_state.mprWidth : g_state.sliceWidth);
  result.viewHeight = result.trace ? g_state.traceHeight
                                   : (result.mpr ? g_state.mprHeight : g_state.sliceHeight);
  const Pane& active = g_panes[std::clamp(g_activePane, 0, kMaxPanes - 1)];
  result.panX = active.panX;
  result.panY = active.panY;
  if (result.viewWidth > 0 && result.viewHeight > 0) {
    float imageAspect = static_cast<float>(result.viewWidth) /
                        static_cast<float>(result.viewHeight);
    if (result.mpr || (result.colourPlane && g_state.viewMode >= 1 && g_state.viewMode <= 3)) {
      const float physicalWidth = static_cast<float>(result.viewWidth) * g_state.viewPixelWidth;
      const float physicalHeight = static_cast<float>(result.viewHeight) * g_state.viewPixelHeight;
      if (physicalHeight > 0.0f) imageAspect = physicalWidth / physicalHeight;
    } else if (g_state.viewMode == 0 && !result.trace) {
      imageAspect = pet::stackPhysicalAspect(result.viewWidth, result.viewHeight, g_state.series);
    }
    const float windowAspect = width / height;
    if (imageAspect > windowAspect) {
      result.scaleY = windowAspect / imageAspect;
    } else {
      result.scaleX = imageAspect / windowAspect;
    }
    result.scaleX *= active.zoom;
    result.scaleY *= active.zoom;
  }
  return result;
}

PaneScale paneScaleOf(int pane, const RECT& area, int viewMode);

void drawImage(HWND window, const RECT& paneRect, int pane) {
  (void)window;
#ifdef _WIN32
  const float width = static_cast<float>(std::max<LONG>(paneRect.right - paneRect.left, 1));
  const float height = static_cast<float>(std::max<LONG>(paneRect.bottom - paneRect.top, 1));
  D3D11_VIEWPORT viewport{};
  viewport.TopLeftX = static_cast<float>(paneRect.left);
  viewport.TopLeftY = static_cast<float>(paneRect.top);
  viewport.Width = width;
  viewport.Height = height;
  viewport.MaxDepth = 1.0f;
  g_state.context->RSSetViewports(1, &viewport);
#endif

  const PaneScale scale = paneScaleOf(pane, paneRect, g_state.viewMode);
  struct Params {
    float width;
    float level;
    float scaleX;
    float scaleY;
    std::uint32_t colourMap;
    std::uint32_t padding0;
    float panX;
    float panY;
    std::uint32_t invertDisplay;
    std::uint32_t rotQuarter;
    std::uint32_t flipH;
    std::uint32_t flipV;
  };
  const pet::ColourMap paneDrawMap =
      (scale.trace && g_vol3d.visible)
          ? g_state.map
          : ((pane >= 0 && pane < kMaxPanes) ? g_panes[pane].map : g_state.map);
  const int pIdx = std::clamp(pane, 0, kMaxPanes - 1);
  const bool apply2dXform = !scale.trace;
  Params params{g_state.displayMip ? 255.0f : g_state.windowWidth,
           g_state.displayMip ? 127.5f : g_state.windowLevel,
           scale.scaleX,
           scale.scaleY,
           static_cast<std::uint32_t>(paneDrawMap),
           (scale.trace && g_vol3d.visible && g_vol3d.mode == 2)
               ? 2u
               : ((scale.trace && g_state.viewMode == 5) ? 1u : 0u),
           scale.panX,
           scale.panY,
           paneInvert(pane) ? 1u : 0u,
           apply2dXform ? static_cast<std::uint32_t>(g_panes[pIdx].rotQuarter & 3) : 0u,
           (apply2dXform && g_panes[pIdx].flipH) ? 1u : 0u,
           (apply2dXform && g_panes[pIdx].flipV) ? 1u : 0u};
#ifdef _WIN32
  g_state.context->UpdateSubresource(g_state.constantBuffer, 0, nullptr, &params, 0, 0);

  g_state.context->IASetInputLayout(nullptr);
  g_state.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  g_state.context->VSSetShader(g_state.vertexShader, nullptr, 0);
  ID3D11PixelShader* pixelShader = g_state.pixelShader;
  if (scale.trace && g_state.tracePixelShader) {
    pixelShader = g_state.tracePixelShader;
  } else if (!scale.trace && g_state.sliceIsColour && g_state.colourShader) {
    pixelShader = g_state.colourShader;
  }
  g_state.context->PSSetShader(pixelShader, nullptr, 0);
  g_state.context->PSSetConstantBuffers(0, 1, &g_state.constantBuffer);
  // Вершинный шейдер берёт из этого же буфера scaleX/scaleY.
  g_state.context->VSSetConstantBuffers(0, 1, &g_state.constantBuffer);
  g_state.context->RSSetState(g_state.rasterizer);
  ID3D11ShaderResourceView* view =
      scale.trace ? g_state.traceView
                  : (g_state.sliceIsColour ? g_state.colourView
                                           : ((scale.mpr && !g_state.mprDisplayFromSlice)
                                                  ? g_state.mprView
                                                  : g_state.sliceView));
  ID3D11ShaderResourceView* views[2] = {view, g_state.colourView};
  g_state.context->PSSetShaderResources(0, 2, views);
  g_state.context->PSSetSamplers(0, 1, &g_state.sampler);
  g_state.context->Draw(3, 0);
#else
  static_assert(sizeof(params) == 48);
  g_state.setParams(params);
  const GLuint texture = scale.trace ? g_state.traceTexture
                       : g_state.sliceIsColour ? g_state.colourTexture
                       : scale.mpr && !g_state.mprDisplayFromSlice ? g_state.mprTexture
                       : g_state.sliceTexture;
  g_state.draw(g_state.imageShader, texture, scale.trace ? 2 : (g_state.sliceIsColour ? 1 : 0),
               paneRect.left, paneRect.top, std::max<LONG>(paneRect.right - paneRect.left, 1),
               std::max<LONG>(paneRect.bottom - paneRect.top, 1));
#endif
}

// Поверхность измерений: DIB на всё окно, маджента — прозрачный ключ.
bool g_chromeCacheValid = false;
std::wstring g_overlayStaticSignature;

bool ensureOverlaySurface(int width, int height) {
  if (width <= 0 || height <= 0) return false;
  const int uiScale = g_uiScale > 0 ? g_uiScale : 1;
  if (g_state.overlayDc && g_state.overlayWidth == width && g_state.overlayHeight == height &&
      g_state.overlayScale == uiScale) {
    return true;
  }
  if (g_state.overlayOldBitmap && g_state.overlayDc) {
    SelectObject(g_state.overlayDc, g_state.overlayOldBitmap);
    g_state.overlayOldBitmap = nullptr;
  }
  if (g_state.overlayBitmap) DeleteObject(g_state.overlayBitmap);
  g_state.overlayBitmap = nullptr;
  if (!g_state.overlayDc) g_state.overlayDc = CreateCompatibleDC(nullptr);
  if (!g_state.overlayDc) return false;

  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width * uiScale;
  info.bmiHeader.biHeight = -height * uiScale;   // первая строка DIB — верхняя
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  g_state.overlayBitmap =
      CreateDIBSection(g_state.overlayDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!g_state.overlayBitmap || !bits) {
    g_state.overlayBitmap = nullptr;
    return false;
  }
  g_state.overlayBits = bits;
#ifndef _WIN32
  SetBitmapDeviceScale(g_state.overlayBitmap, uiScale);
#endif
  g_state.overlayOldBitmap = SelectObject(g_state.overlayDc, g_state.overlayBitmap);
  g_state.overlayWidth = width;
  g_state.overlayHeight = height;
  g_state.overlayScale = uiScale;
  g_state.overlaySignature.clear();   // новая поверхность — рисовать заново
  g_chromeCacheValid = false;
  g_overlayStaticSignature.clear();

#ifdef _WIN32
  if (g_state.overlayView) {
    g_state.overlayView->Release();
    g_state.overlayView = nullptr;
  }
  if (g_state.overlayTexture) {
    g_state.overlayTexture->Release();
    g_state.overlayTexture = nullptr;
  }
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(width);
  desc.Height = static_cast<UINT>(height);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(g_state.device->CreateTexture2D(&desc, nullptr, &g_state.overlayTexture))) return false;
  return SUCCEEDED(g_state.device->CreateShaderResourceView(g_state.overlayTexture, nullptr,
                                                            &g_state.overlayView));
#else
  if (glrender::allocate(g_state.overlayTexture, width * uiScale, height * uiScale, GL_RGBA8,
                         g_state.error)) return true;
  g_state.overlayWidth = 0;
  return false;
#endif
}

bool ensureFrameSurface(int width, int height) {
  if (width <= 0 || height <= 0) return false;
#ifdef _WIN32
  if (g_state.frameView && g_state.frameWidth == width && g_state.frameHeight == height) {
    return true;
  }
  releaseCom(g_state.frameView);
  releaseCom(g_state.frameTexture);
  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = static_cast<UINT>(width);
  desc.Height = static_cast<UINT>(height);
  desc.MipLevels = 1;
  desc.ArraySize = 1;
  // CopyResource копирует только между одинаковыми форматами. Back buffer
  // создан как R8G8B8A8_UNORM: кэш в B8G8R8A8 оставался пустым, и каждый
  // «покойный» кадр рисовал чёрное вместо изображения.
  desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  desc.SampleDesc.Count = 1;
  desc.Usage = D3D11_USAGE_DEFAULT;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(g_state.device->CreateTexture2D(&desc, nullptr, &g_state.frameTexture))) return false;
  if (FAILED(g_state.device->CreateShaderResourceView(g_state.frameTexture, nullptr,
                                                      &g_state.frameView))) {
    return false;
  }
#else
  if (g_state.frameTexture && g_state.frameWidth == width && g_state.frameHeight == height) return true;
  if (!glrender::allocate(g_state.frameTexture, width, height, GL_RGBA8, g_state.error)) return false;
#endif
  g_state.frameWidth = width;
  g_state.frameHeight = height;
  return true;
}

void cacheFrame(int width, int height) {
  if (!ensureFrameSurface(width, height)) return;
#ifdef _WIN32
  ID3D11Resource* back = nullptr;
  g_state.renderTarget->GetResource(&back);
  if (!back) return;
  g_state.context->CopyResource(g_state.frameTexture, back);
  back->Release();
#else
  glrender::copyFrame(g_state.renderTarget.texture, g_state.frameTexture, width, height);
#endif
}

void drawCachedFrame(int width, int height) {
#ifdef _WIN32
  if (!g_state.frameView || !g_state.panelShader || !g_state.panelVertexShader) return;
  if (g_state.frameWidth != width || g_state.frameHeight != height) return;
  D3D11_VIEWPORT viewport{};
  viewport.Width = static_cast<float>(width);
  viewport.Height = static_cast<float>(height);
  viewport.MaxDepth = 1.0f;
  g_state.context->RSSetViewports(1, &viewport);
  g_state.context->IASetInputLayout(nullptr);
  g_state.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  g_state.context->VSSetShader(g_state.panelVertexShader, nullptr, 0);
  g_state.context->PSSetShader(g_state.panelShader, nullptr, 0);
  g_state.context->PSSetShaderResources(0, 1, &g_state.frameView);
  g_state.context->PSSetSamplers(0, 1, &g_state.sampler);
  g_state.context->Draw(3, 0);
#else
  glrender::copyFrame(g_state.frameTexture, g_state.renderTarget.texture, width, height);
#endif
}

// Определения ниже по файлу: геометрия объёма и перевод координат нужны и
// finishAnnotation, и слою измерений, который рисуется раньше.
pet::VolumeGrid ctGeometry();
struct PaneGeom {
  const pet::DicomSeries* series = nullptr;
  int width = 0;
  int height = 0;
  int depth = 0;
  bool ok = false;
};
PaneGeom geomForPane(int pane);
pet::VolumeGrid gridFromGeom(const PaneGeom& geom);
int axisSizeOf(int axis, const PaneGeom& geom);
bool samePatientSpace(const pet::VolumeGrid& a, const pet::VolumeGrid& b,
                      const pet::DicomSeries& seriesA, const pet::DicomSeries& seriesB);
void gridCoords(const pet::VolumeGrid& grid, const double mm[3], double out[3]);
bool voxelToPlanePixel(const double voxel[3], int viewMode, double& px, double& py,
                       double& fixed);
bool planePixelToScreen(const RECT& area, const PaneScale& scale, double px, double py,
                        double& sx, double& sy);
PaneScale paneScaleOf(int pane, const RECT& area, int viewMode);
void gridPointMm(const pet::VolumeGrid& grid, const double voxel[3], double out[3]);
std::size_t thresholdMaskSize(const pet::VoiBox& box);

struct PlaneView {
  int pane = 0;
  RECT area{};
  PaneScale scale{};
  int viewMode = 0;
  int index = 0;
};

PlaneView planeViewOf(int pane, int width, int height) {
  PlaneView view;
  view.pane = pane;
  view.area = paneRect(pane, width, height);
  view.viewMode = g_panes[pane].viewMode;
  view.index = view.viewMode == 0 ? g_panes[pane].sliceIndex : g_panes[pane].mprIndex;
  view.scale = paneScaleOf(pane, view.area, view.viewMode);
  return view;
}

// Сечение VOI выбранной плоскостью. Для сферы это окружность радиуса
// sqrt(r² - d²), для коробки — прямоугольник; координаты в пикселях плоскости.
bool voiCrossSection(const Annotation& annotation, const PlaneView& view,
                     double& px, double& py, double& rx, double& ry, bool& rectangle) {
  const int vm = view.viewMode;
  if (vm < 0 || vm > 3) return false;
  const pet::VolumeGrid ct = ctGeometry();
  if (ct.width <= 0 || ct.height <= 0 || ct.depth <= 0) return false;
  const double spacing[3] = {ct.spacingX, ct.spacingY, ct.spacingZ};
  double centre[3] = {0, 0, 0};
  gridCoords(ct, annotation.centreMm, centre);
  double half[3] = {0, 0, 0};
  for (int axis = 0; axis < 3; ++axis) {
    half[axis] = annotation.sizeMm[axis] * 0.5 / (spacing[axis] > 1e-6 ? spacing[axis] : 1.0);
  }
  MprAxes axes = vm == 0 ? MprAxes{2, {0, 1}, {1, 1}, false} : mprAxes(vm);
  rectangle = annotation.rect;
  if (!annotation.rect) {
    const double d = view.index - centre[axes.fixedAxis];
    if (std::fabs(d) > std::max(half[axes.fixedAxis], 1e-6)) return false;
    const double fraction = std::sqrt(std::max(0.0, 1.0 -
        (d * d) / std::max(half[axes.fixedAxis] * half[axes.fixedAxis], 1e-6)));
    rx = half[axes.u.axis] * fraction;
    ry = half[axes.v.axis] * fraction;
    double fixed = 0.0;
    return voxelToPlanePixel(centre, vm, px, py, fixed);
  }
  if (view.index < centre[axes.fixedAxis] - half[axes.fixedAxis] ||
      view.index > centre[axes.fixedAxis] + half[axes.fixedAxis]) return false;
  double a[3] = {centre[0], centre[1], centre[2]};
  double b[3] = {centre[0], centre[1], centre[2]};
  a[axes.u.axis] -= half[axes.u.axis];
  b[axes.u.axis] += half[axes.u.axis];
  a[axes.v.axis] -= half[axes.v.axis];
  b[axes.v.axis] += half[axes.v.axis];
  double ax = 0, ay = 0, bx = 0, by = 0, fixed = 0;
  if (!voxelToPlanePixel(a, vm, ax, ay, fixed) ||
      !voxelToPlanePixel(b, vm, bx, by, fixed)) return false;
  px = (ax + bx) * 0.5;
  py = (ay + by) * 0.5;
  rx = std::fabs(bx - ax) * 0.5;
  ry = std::fabs(by - ay) * 0.5;
  return true;
}

// Ось сетки VOI, соответствующая оси объёма КТ: у ПЭТ и КТ могут быть разные
// direction cosines, поэтому индекс среза нельзя просто скопировать.
int gridAxisFor(const pet::VolumeGrid& grid, const pet::VolumeGrid& ct, int ctAxis) {
  const double* ctDir = ctAxis == 0 ? ct.rowDirection
                        : ctAxis == 1 ? ct.columnDirection : ct.normalDirection;
  const double* dirs[3] = {grid.rowDirection, grid.columnDirection, grid.normalDirection};
  int best = 0;
  double score = -1.0;
  for (int axis = 0; axis < 3; ++axis) {
    double dot = 0.0;
    for (int i = 0; i < 3; ++i) dot += ctDir[i] * dirs[axis][i];
    if (std::fabs(dot) > score) {
      score = std::fabs(dot);
      best = axis;
    }
  }
  return best;
}

// Рамка куба в виде точного сечения плоскостью, а не проекции всех восьми
// углов. На сагиттальных срезах проекция давала «ящик» через весь объём:
// сечение же показывает только ту часть куба, которая реально лежит на этом
// срезе, поэтому и на МРТ+ПЭТ контур совпадает с маской.
struct ThresholdHandlePoint {
  double px = 0.0, py = 0.0;   // пиксели плоскости
  double u = 0.0, v = 0.0;     // индексы сетки вдоль uAxis/vAxis
  bool uLow = false, uHigh = false, vLow = false, vHigh = false;
};

struct ThresholdFrame {
  bool valid = false;
  int uAxis = 0, vAxis = 1, fixedAxis = 2;
  bool aligned = false;                  // ось куба совпадает с нормалью среза
  std::vector<ThresholdHandlePoint> hull;
  std::vector<ThresholdHandlePoint> handles;

  bool contains(double px, double py) const {
    bool inside = false;
    for (std::size_t i = 0, j = hull.size(); i < hull.size(); j = i++) {
      const double yi = hull[i].py, yj = hull[j].py;
      const double xi = hull[i].px, xj = hull[j].px;
      if ((yi > py) != (yj > py) &&
          px < (xj - xi) * (py - yi) / ((yj - yi) != 0.0 ? (yj - yi) : 1e-12) + xi) {
        inside = !inside;
      }
    }
    return inside;
  }
};

double gridAxisDot(const pet::VolumeGrid& grid, int gridAxis, const pet::VolumeGrid& ct,
                   int ctAxis) {
  const double* ctDir = ctAxis == 0 ? ct.rowDirection
                        : ctAxis == 1 ? ct.columnDirection : ct.normalDirection;
  const double* dir = gridAxis == 0 ? grid.rowDirection
                      : gridAxis == 1 ? grid.columnDirection : grid.normalDirection;
  double dot = 0.0;
  for (int i = 0; i < 3; ++i) dot += ctDir[i] * dir[i];
  return dot;
}

bool buildThresholdFrame(const PlaneView& view, ThresholdFrame& frame) {
  frame = ThresholdFrame{};
  if (!g_threshold.valid || view.viewMode < 0 || view.viewMode > 3) return false;
  const pet::VolumeGrid& grid = g_threshold.grid;
  const pet::VolumeGrid ct = ctGeometry();
  if (grid.width <= 0 || grid.height <= 0 || grid.depth <= 0 ||
      ct.width <= 0 || ct.height <= 0 || ct.depth <= 0) {
    return false;
  }
  const MprAxes axes = view.viewMode == 0 ? MprAxes{2, {0, 1}, {1, 1}, false}
                                          : mprAxes(view.viewMode);
  const double spacing[3] = {grid.spacingX, grid.spacingY, grid.spacingZ};
  const double loMm[3] = {std::min(g_threshold.loAxis[0], g_threshold.hiAxis[0]),
                          std::min(g_threshold.loAxis[1], g_threshold.hiAxis[1]),
                          std::min(g_threshold.loAxis[2], g_threshold.hiAxis[2])};
  const double hiMm[3] = {std::max(g_threshold.loAxis[0], g_threshold.hiAxis[0]),
                          std::max(g_threshold.loAxis[1], g_threshold.hiAxis[1]),
                          std::max(g_threshold.loAxis[2], g_threshold.hiAxis[2])};
  double loIdx[3] = {loMm[0] / std::max(spacing[0], 1e-6),
                     loMm[1] / std::max(spacing[1], 1e-6),
                     loMm[2] / std::max(spacing[2], 1e-6)};
  double hiIdx[3] = {hiMm[0] / std::max(spacing[0], 1e-6),
                     hiMm[1] / std::max(spacing[1], 1e-6),
                     hiMm[2] / std::max(spacing[2], 1e-6)};
  for (int i = 0; i < 3; ++i) {
    loIdx[i] = std::clamp(loIdx[i], 0.0, static_cast<double>(std::max(
        (i == 0 ? grid.width : i == 1 ? grid.height : grid.depth) - 1, 0)));
    hiIdx[i] = std::clamp(hiIdx[i], 0.0, static_cast<double>(std::max(
        (i == 0 ? grid.width : i == 1 ? grid.height : grid.depth) - 1, 0)));
  }

  const int fixedAxis = gridAxisFor(grid, ct, axes.fixedAxis);
  int remaining[2] = {0, 0};
  int r = 0;
  for (int axis = 0; axis < 3; ++axis) {
    if (axis != fixedAxis) remaining[r++] = axis;
  }
  const int uAxis = std::fabs(gridAxisDot(grid, remaining[0], ct, axes.u.axis)) >=
                            std::fabs(gridAxisDot(grid, remaining[1], ct, axes.u.axis))
                        ? remaining[0] : remaining[1];
  const int vAxis = uAxis == remaining[0] ? remaining[1] : remaining[0];
  frame.uAxis = uAxis;
  frame.vAxis = vAxis;
  frame.fixedAxis = fixedAxis;
  frame.aligned = std::fabs(gridAxisDot(grid, fixedAxis, ct, axes.fixedAxis)) > 0.985;

  double gridCorner[8][3] = {};
  double ctCorner[8][3] = {};
  for (int corner = 0; corner < 8; ++corner) {
    for (int axis = 0; axis < 3; ++axis) {
      gridCorner[corner][axis] = (corner & (1 << axis)) ? hiIdx[axis] : loIdx[axis];
    }
    double mm[3] = {0, 0, 0};
    gridPointMm(grid, gridCorner[corner], mm);
    gridCoords(ct, mm, ctCorner[corner]);
  }

  std::vector<ThresholdHandlePoint> points;
  for (int a = 0; a < 8; ++a) {
    for (int b = a + 1; b < 8; ++b) {
      if ((a ^ b) != 1 && (a ^ b) != 2 && (a ^ b) != 4) continue;
      const double da = ctCorner[a][axes.fixedAxis] - view.index;
      const double db = ctCorner[b][axes.fixedAxis] - view.index;
      if ((da < 0.0 && db < 0.0) || (da > 0.0 && db > 0.0)) continue;
      const double denominator = da - db;
      std::vector<double> cuts;
      if (std::fabs(denominator) <= 1e-9) {
        // Ребро целиком лежит в плоскости среза — берём оба конца.
        if (std::fabs(da) <= 1e-9) cuts = {0.0, 1.0};
      } else {
        cuts = {std::clamp(da / denominator, 0.0, 1.0)};
      }
      for (double t : cuts) {
        double ctPoint[3] = {0, 0, 0};
        double gridPoint[3] = {0, 0, 0};
        for (int axis = 0; axis < 3; ++axis) {
          ctPoint[axis] = ctCorner[a][axis] + (ctCorner[b][axis] - ctCorner[a][axis]) * t;
          gridPoint[axis] = gridCorner[a][axis] + (gridCorner[b][axis] - gridCorner[a][axis]) * t;
        }
        double px = 0, py = 0, fixed = 0;
        if (!voxelToPlanePixel(ctPoint, view.viewMode, px, py, fixed)) continue;
        bool duplicate = false;
        for (const ThresholdHandlePoint& existing : points) {
          if (std::hypot(existing.px - px, existing.py - py) < 0.6) {
            duplicate = true;
            break;
          }
        }
        if (duplicate) continue;
        ThresholdHandlePoint point;
        point.px = px;
        point.py = py;
        point.u = gridPoint[uAxis];
        point.v = gridPoint[vAxis];
        points.push_back(point);
      }
    }
  }
  if (points.size() < 3) return false;

  std::stable_sort(points.begin(), points.end(), [](const ThresholdHandlePoint& a,
                                                    const ThresholdHandlePoint& b) {
    return a.px == b.px ? a.py < b.py : a.px < b.px;
  });
  const auto cross = [](const ThresholdHandlePoint& o, const ThresholdHandlePoint& a,
                        const ThresholdHandlePoint& b) {
    return (a.px - o.px) * (b.py - o.py) - (a.py - o.py) * (b.px - o.px);
  };
  std::vector<ThresholdHandlePoint> lower;
  for (const ThresholdHandlePoint& point : points) {
    while (lower.size() >= 2 &&
           cross(lower[lower.size() - 2], lower[lower.size() - 1], point) <= 0.0) {
      lower.pop_back();
    }
    lower.push_back(point);
  }
  std::vector<ThresholdHandlePoint> upper;
  for (auto it = points.rbegin(); it != points.rend(); ++it) {
    while (upper.size() >= 2 &&
           cross(upper[upper.size() - 2], upper[upper.size() - 1], *it) <= 0.0) {
      upper.pop_back();
    }
    upper.push_back(*it);
  }
  lower.pop_back();
  upper.pop_back();
  std::vector<ThresholdHandlePoint> hull = lower;
  hull.insert(hull.end(), upper.begin(), upper.end());
  if (hull.size() < 3) return false;
  for (ThresholdHandlePoint& point : hull) {
    point.uLow = std::fabs(point.u - loIdx[uAxis]) < 1e-3;
    point.uHigh = std::fabs(point.u - hiIdx[uAxis]) < 1e-3;
    point.vLow = std::fabs(point.v - loIdx[vAxis]) < 1e-3;
    point.vHigh = std::fabs(point.v - hiIdx[vAxis]) < 1e-3;
  }
  frame.hull = hull;
  frame.handles = hull;
  // Середины сторон — чтобы можно было тянуть одну ось, не задевая вторую.
  for (std::size_t i = 0; i < hull.size(); ++i) {
    const ThresholdHandlePoint& a = hull[i];
    const ThresholdHandlePoint& b = hull[(i + 1) % hull.size()];
    ThresholdHandlePoint mid;
    mid.px = (a.px + b.px) * 0.5;
    mid.py = (a.py + b.py) * 0.5;
    mid.u = (a.u + b.u) * 0.5;
    mid.v = (a.v + b.v) * 0.5;
    mid.uLow = a.uLow && b.uLow;
    mid.uHigh = a.uHigh && b.uHigh;
    mid.vLow = a.vLow && b.vLow;
    mid.vHigh = a.vHigh && b.vHigh;
    bool duplicate = false;
    for (const ThresholdHandlePoint& existing : frame.handles) {
      if (std::hypot(existing.px - mid.px, existing.py - mid.py) < 2.0) {
        duplicate = true;
        break;
      }
    }
    if (!duplicate) frame.handles.push_back(mid);
  }
  frame.valid = true;
  return true;
}

bool thresholdPointScreen(const PlaneView& view, const ThresholdHandlePoint& point,
                          POINT& out) {
  double sx = 0, sy = 0;
  if (!planePixelToScreen(view.area, view.scale, point.px, point.py, sx, sy)) return false;
  out.x = static_cast<LONG>(view.area.left + sx);
  out.y = static_cast<LONG>(view.area.top + sy);
  return true;
}

// Пороговый VOI: рамка и закрашенные воксели, реально вошедшие в статистику.
// Срез выбирается по мм, а не по индексу КТ: иначе на фьюжне маска «уезжала»
// на соседние кадры и вылезала за куб.
void drawThresholdSliceContour(HDC dc, const PlaneView& view, const pet::VolumeGrid& ct) {
  if (!g_threshold.valid || g_threshold.mask.empty() || ct.width <= 0) return;
  const pet::VolumeGrid& grid = g_threshold.grid;
  const MprAxes axes = view.viewMode == 0 ? MprAxes{2, {0, 1}, {1, 1}, false}
                                          : mprAxes(view.viewMode);
  const int gridAxis = gridAxisFor(grid, ct, axes.fixedAxis);
  double cv[3] = {ct.width * 0.5, ct.height * 0.5, ct.depth * 0.5};
  if (view.viewMode == 0) {
    cv[2] = static_cast<double>(view.index);
  } else if (view.viewMode >= 1 && view.viewMode <= 3) {
    cv[axes.fixedAxis] = static_cast<double>(view.index);
  } else {
    return;
  }
  double mm[3] = {0, 0, 0};
  gridPointMm(ct, cv, mm);
  double gi[3] = {0, 0, 0};
  gridCoords(grid, mm, gi);
  const int slice = static_cast<int>(std::llround(gi[gridAxis]));
  // Срез панели может лежать вне куба (другая серия, другой срез): контур
  // тогда не рисуем, а не индексируем маску наугад.
  const int boxLo = std::min(gridAxis == 0 ? g_threshold.box.x0 : gridAxis == 1 ? g_threshold.box.y0 : g_threshold.box.z0,
                             gridAxis == 0 ? g_threshold.box.x1 : gridAxis == 1 ? g_threshold.box.y1 : g_threshold.box.z1);
  const int boxHi = std::max(gridAxis == 0 ? g_threshold.box.x0 : gridAxis == 1 ? g_threshold.box.y0 : g_threshold.box.z0,
                             gridAxis == 0 ? g_threshold.box.x1 : gridAxis == 1 ? g_threshold.box.y1 : g_threshold.box.z1);
  if (slice < boxLo || slice > boxHi) {
    crumb("threshold contour: slice outside cube");
    return;
  }
  // Пока тянем ручку, box уже мог вырасти, а маска ещё старая. Без этой
  // проверки voiContourSlice читает за конец буфера — отсюда вылет 0xC0000005
  // на «увеличил пороговый VOI».
  if (g_threshold.mask.size() != thresholdMaskSize(g_threshold.box)) {
    crumb("threshold contour: mask/box mismatch");
    return;
  }
  const int uAxis = gridAxis == 0 ? 1 : 0;
  const int vAxis = gridAxis == 2 ? 1 : 2;
  const std::vector<pet::ContourSegment> segments =
      pet::voiContourSlice(g_threshold.mask.data(), g_threshold.box, gridAxis, slice);
  if (segments.empty()) return;
  HPEN pen = CreatePen(PS_SOLID, 2, RGB(255, 140, 60));
  HGDIOBJ old = SelectObject(dc, pen);
  for (const pet::ContourSegment& segment : segments) {
    double a[3] = {0, 0, 0};
    double b[3] = {0, 0, 0};
    a[gridAxis] = b[gridAxis] = static_cast<double>(slice);
    a[uAxis] = segment.u0;
    a[vAxis] = segment.v0;
    b[uAxis] = segment.u1;
    b[vAxis] = segment.v1;
    double am[3] = {0, 0, 0};
    double bm[3] = {0, 0, 0};
    gridPointMm(grid, a, am);
    gridPointMm(grid, b, bm);
    double av[3] = {0, 0, 0};
    double bv[3] = {0, 0, 0};
    gridCoords(ct, am, av);
    gridCoords(ct, bm, bv);
    double ax = 0, ay = 0, bx = 0, by = 0, fixed = 0;
    if (!voxelToPlanePixel(av, view.viewMode, ax, ay, fixed) ||
        !voxelToPlanePixel(bv, view.viewMode, bx, by, fixed)) {
      continue;
    }
    double sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
    if (!planePixelToScreen(view.area, view.scale, ax, ay, sx0, sy0) ||
        !planePixelToScreen(view.area, view.scale, bx, by, sx1, sy1)) {
      continue;
    }
    MoveToEx(dc, static_cast<int>(view.area.left + sx0), static_cast<int>(view.area.top + sy0),
             nullptr);
    LineTo(dc, static_cast<int>(view.area.left + sx1), static_cast<int>(view.area.top + sy1));
  }
  SelectObject(dc, old);
  DeleteObject(pen);
}

// Пиксель слоя измерений напрямую в DIB. SetPixelV стоит микросекунды, и
// заливка порогового VOI (сотни тысяч точек на кадр, а при протяжке — на
// каждый кадр) превращалась в рывки. Прямая запись в 32-битный DIB в
// десятки раз дешевле и даёт тот же результат.
inline bool putOverlayPixel(int x, int y, COLORREF colour) {
  if (!g_state.overlayBits) return false;
  if (x < 0 || y < 0 || x >= g_state.overlayWidth || y >= g_state.overlayHeight) return false;
  auto* bits = static_cast<std::uint32_t*>(g_state.overlayBits);
  const std::uint32_t value = static_cast<std::uint32_t>(GetBValue(colour)) |
                              (static_cast<std::uint32_t>(GetGValue(colour)) << 8) |
                              (static_cast<std::uint32_t>(GetRValue(colour)) << 16);
  // DIB на HiDPI в scale раз крупнее логической сетки: точка — квадрат scale×scale.
  const int s = g_state.overlayScale > 0 ? g_state.overlayScale : 1;
  const std::size_t stride = static_cast<std::size_t>(g_state.overlayWidth) * s;
  const std::size_t at = static_cast<std::size_t>(y * s) * stride + static_cast<std::size_t>(x * s);
  for (int dy = 0; dy < s; ++dy)
    for (int dx = 0; dx < s; ++dx) bits[at + static_cast<std::size_t>(dy) * stride + dx] = value;
  return true;
}

// Сколько точек заливки порогового VOI реально легло на кадр каждой панели.
// Нужно проверке «VOI виден в обоих окнах» и ничего не стоит в работе.
int g_thresholdFillWrites[kMaxPanes] = {};
int g_thrDbgPane = -1;
void drawThresholdOverlay(HDC dc, const PlaneView& view, const pet::VolumeGrid& ct,
                          HPEN contourPen) {
  (void)contourPen;
  ThresholdFrame frame;
  const bool hasFrame = buildThresholdFrame(view, frame);
  // Сечение маски — отдельно от рамки куба: на сагиттальном срезе рамка
  // иногда не собиралась в многоугольник, и VOI пропадал целиком.
  // На протяжке ручки контур по старой маске только путает и стоит дорого.
  if (!g_handle.active) drawThresholdSliceContour(dc, view, ct);
  if (!hasFrame) return;

  const pet::VolumeGrid& grid = g_threshold.grid;
  const pet::VoiBox& box = g_threshold.box;
  const int lo[3] = {std::min(box.x0, box.x1), std::min(box.y0, box.y1),
                     std::min(box.z0, box.z1)};
  const int hi[3] = {std::max(box.x0, box.x1), std::max(box.y0, box.y1),
                     std::max(box.z0, box.z1)};
  const int dim[3] = {hi[0] - lo[0] + 1, hi[1] - lo[1] + 1, hi[2] - lo[2] + 1};

  // Во время протяжки ручки заливка по экрану — главный тормоз: сотни тысяч
  // преобразований на каждый WM_MOUSEMOVE. Рамку и ручки рисуем всегда, а
  // заливку и сечение маски оставляем на паузу / отпускание.
  const bool skipFill = g_handle.active;
  if (!skipFill && g_threshold.mask.size() == thresholdMaskSize(box)) {
    // Идём по экрану, а не по вокселям маски: ПЭТ-сетка крупнее КТ (шаг
    // 2–4 мм против 0.5 мм), и при проверке «попал ли воксель в текущий
    // срез» заливка появлялась только на каждом N-м срезе и пропадала при
    // листании. Здесь для каждого экранного пикселя берём мм плоскости,
    // переводим в индексы сетки маски и проверяем бит — зона непрерывна
    // на всех срезах, включая MPR и косые серии.
    const COLORREF fill = RGB(255, 168, 72);
    const double paneWidth =
        static_cast<double>(std::max<LONG>(view.area.right - view.area.left, 1));
    const double paneHeight =
        static_cast<double>(std::max<LONG>(view.area.bottom - view.area.top, 1));
    // На большом ПЭТ/МРТ шаг 3 даёт заметно меньше работы без потери читаемости.
    constexpr int kStep = 3;
    int minX = view.area.right;
    int maxX = view.area.left;
    int minY = view.area.bottom;
    int maxY = view.area.top;
    for (const ThresholdHandlePoint& point : frame.hull) {
      POINT screen{};
      if (!thresholdPointScreen(view, point, screen)) continue;
      minX = std::min(minX, static_cast<int>(screen.x) - 2);
      maxX = std::max(maxX, static_cast<int>(screen.x) + 2);
      minY = std::min(minY, static_cast<int>(screen.y) - 2);
      maxY = std::max(maxY, static_cast<int>(screen.y) + 2);
    }
    minX = std::max(minX, static_cast<int>(view.area.left));
    maxX = std::min(maxX, static_cast<int>(view.area.right));
    minY = std::max(minY, static_cast<int>(view.area.top));
    maxY = std::min(maxY, static_cast<int>(view.area.bottom));
    for (int sy = minY; sy < maxY; sy += kStep) {
      for (int sx = minX; sx < maxX; sx += kStep) {
        if (view.scale.viewWidth <= 0 || view.scale.viewHeight <= 0 ||
            view.scale.scaleX <= 0.0 || view.scale.scaleY <= 0.0) break;
        const double nx = (sx - view.area.left) / paneWidth;
        const double ny = (sy - view.area.top) / paneHeight;
        const double planeX = ((nx - 0.5 - view.scale.panX) / view.scale.scaleX + 0.5) *
                              view.scale.viewWidth;
        const double planeY = ((ny - 0.5 - view.scale.panY) / view.scale.scaleY + 0.5) *
                              view.scale.viewHeight;
        if (!frame.contains(planeX, planeY)) continue;
        double cv[3] = {0, 0, 0};
        if (view.viewMode == 0) {
          cv[0] = planeX; cv[1] = planeY; cv[2] = static_cast<double>(view.index);
        } else if (view.viewMode >= 1 && view.viewMode <= 3) {
          const MprAxes axes = mprAxes(view.viewMode);
          const double inversedU = static_cast<double>(axisSize(axes.u.axis) - 1) - planeX;
          cv[axes.u.axis] = axes.u.sign < 0 ? inversedU : planeX;
          cv[axes.v.axis] = axes.vFlip
                                ? static_cast<double>(axisSize(axes.v.axis) - 1) - planeY
                                : planeY;
          cv[axes.fixedAxis] = static_cast<double>(view.index);
        } else continue;
        double mm[3] = {0, 0, 0};
        gridPointMm(ct, cv, mm);
        double gi[3] = {0, 0, 0};
        gridCoords(grid, mm, gi);
        const int x = static_cast<int>(std::lround(gi[0])) - lo[0];
        const int y = static_cast<int>(std::lround(gi[1])) - lo[1];
        const int z = static_cast<int>(std::lround(gi[2])) - lo[2];
        if (x < 0 || y < 0 || z < 0 || x >= dim[0] || y >= dim[1] || z >= dim[2]) continue;
        const std::size_t at = (static_cast<std::size_t>(z) * dim[1] + y) * dim[0] + x;
        if (at >= g_threshold.mask.size() || !g_threshold.mask[at]) continue;
        if (putOverlayPixel(sx, sy, fill) && g_thrDbgPane >= 0 && g_thrDbgPane < kMaxPanes) {
          ++g_thresholdFillWrites[g_thrDbgPane];
        }
        putOverlayPixel(sx + 1, sy, fill);
        putOverlayPixel(sx, sy + 1, fill);
        putOverlayPixel(sx + 1, sy + 1, fill);
      }
    }
  }

  // Рамка — точное сечение куба. Заливка говорит, что реально вошло в порог,
  // а пунктир — где границы самого куба.
  std::vector<POINT> polygon;
  polygon.reserve(frame.hull.size());
  for (const ThresholdHandlePoint& point : frame.hull) {
    POINT screen{};
    if (!thresholdPointScreen(view, point, screen)) continue;
    polygon.push_back(screen);
  }
  HPEN framePen = CreatePen(PS_DOT, 1, RGB(255, 214, 64));
  HGDIOBJ oldPen = SelectObject(dc, framePen);
  HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
  if (polygon.size() >= 3) {
    Polygon(dc, polygon.data(), static_cast<int>(polygon.size()));
  } else if (polygon.size() == 2) {
    MoveToEx(dc, polygon[0].x, polygon[0].y, nullptr);
    LineTo(dc, polygon[1].x, polygon[1].y);
  }
  SelectObject(dc, oldBrush);
  SelectObject(dc, oldPen);
  DeleteObject(framePen);

  HBRUSH brush = CreateSolidBrush(RGB(96, 148, 240));
  HGDIOBJ old = SelectObject(dc, brush);
  HPEN handlePen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
  HGDIOBJ oldHandlePen = SelectObject(dc, handlePen);
  for (const ThresholdHandlePoint& point : frame.handles) {
    POINT screen{};
    if (!thresholdPointScreen(view, point, screen)) continue;
    Rectangle(dc, screen.x - 4, screen.y - 4, screen.x + 5, screen.y + 5);
  }
  SelectObject(dc, oldHandlePen);
  SelectObject(dc, old);
  DeleteObject(handlePen);
  DeleteObject(brush);

  // Маркер вокселя с максимумом (SUVmax / сырой max) внутри порогового VOI.
  if (g_threshold.hasMax && !g_handle.active) {
    double gi[3] = {0, 0, 0};
    gridCoords(ct, g_threshold.maxMm, gi);
    double planeX = 0, planeY = 0, fixed = 0;
    // Маркер максимума — это точка в 3D: на срезах, не проходящих через неё
    // (и при листании, и в MPR), его быть не должно. Раньше условие не
    // проверялось, и крестик оставался на экране на всех срезах, «перемещаясь»
    // вместе с пролистыванием.
    if (voxelToPlanePixel(gi, view.viewMode, planeX, planeY, fixed) &&
        std::fabs(fixed - static_cast<double>(view.index)) <= 0.5) {
      double sx = 0, sy = 0;
      if (planePixelToScreen(view.area, view.scale, planeX, planeY, sx, sy)) {
        const int cx = static_cast<int>(view.area.left + sx);
        const int cy = static_cast<int>(view.area.top + sy);
        HPEN maxPen = CreatePen(PS_SOLID, 2, RGB(0, 255, 180));
        HGDIOBJ oldMax = SelectObject(dc, maxPen);
        MoveToEx(dc, cx - 8, cy, nullptr);
        LineTo(dc, cx + 9, cy);
        MoveToEx(dc, cx, cy - 8, nullptr);
        LineTo(dc, cx, cy + 9);
        Ellipse(dc, cx - 3, cy - 3, cx + 4, cy + 4);
        SelectObject(dc, oldMax);
        DeleteObject(maxPen);
      }
    }
  }
}

// Контур VOI на всех видимых панелях и во всех плоскостях: состояние вида
// берём из g_panes, а не из глобальных полей активной панели.
void drawMeasurementBadge(HDC dc, int number, int x, int y, COLORREF colour);
void drawVoiProjections(HDC dc, int width, int height) {
  // Рамка и контур порогового VOI считаются в сетке активной серии.
  // Когда активно окно ПЭТ, левый фьюжн получал чужую геометрию: VOI
  // пропадал с фьюжна и мог появиться на ПЭТ. Для каждой панели на время
  // отрисовки подставляем её собственную серию.
  const int overlayActivePane = g_activePane;
  HPEN pen = CreatePen(PS_SOLID, 2, RGB(255, 214, 64));
  HPEN contourPen = CreatePen(PS_SOLID, 1, RGB(255, 140, 60));
  HGDIOBJ oldPen = SelectObject(dc, pen);
  HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
  for (int pane = 0; pane < g_layout; ++pane) {
    const int saved = SaveDC(dc);
    loadPane(pane);
    const pet::VolumeGrid ct = ctGeometry();
    const PlaneView view = planeViewOf(pane, width, height);
    IntersectClipRect(dc, view.area.left, view.area.top, view.area.right, view.area.bottom);
    for (const Annotation& annotation : g_annotations) {
      if (!annotation.hasVolume) continue;
      if (annotation.tool == kToolThresholdVoi) continue;   // своя рамка ниже
      double px = 0, py = 0, rx = 0, ry = 0;
      bool rectangle = false;
      if (!voiCrossSection(annotation, view, px, py, rx, ry, rectangle)) continue;
      double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
      if (!planePixelToScreen(view.area, view.scale, px - rx, py - ry, x0, y0) ||
          !planePixelToScreen(view.area, view.scale, px + rx, py + ry, x1, y1)) continue;
      const int left = static_cast<int>(view.area.left + std::min(x0, x1));
      const int right = static_cast<int>(view.area.left + std::max(x0, x1));
      const int top = static_cast<int>(view.area.top + std::min(y0, y1));
      const int bottom = static_cast<int>(view.area.top + std::max(y0, y1));
      SelectObject(dc, pen);
      if (rectangle) Rectangle(dc, left, top, right, bottom);
      else Ellipse(dc, left, top, right, bottom);
    }
    // Пороговый VOI: контур именно этого среза и ручки рамки во всех плоскостях.
    // Их может быть несколько: рисуем каждый, временно делая его активным.
    g_thrDbgPane = pane;
    g_thresholdFillWrites[pane] = 0;
    const int savedThreshold = g_thresholdActive;
    const int thresholdCount = g_thresholdBank.empty() ? 1 : static_cast<int>(g_thresholdBank.size());
    for (int ti = 0; ti < thresholdCount; ++ti) {
    if (!g_thresholdBank.empty()) g_thresholdActive = ti;
    if (!g_threshold.valid) continue;
    drawThresholdOverlay(dc, view, ct, contourPen);
    // Пороговый VOI помечается номером, а цифры идут в нижний список: так
    // рамка не закрывает очаг там, где её как раз и рассматривают.
    if (g_threshold.valid) {
      for (std::size_t index = 0; index < g_annotations.size(); ++index) {
        const Annotation& annotation = g_annotations[index];
        if (annotation.tool != kToolThresholdVoi || annotation.text.empty()) continue;
        if (annotation.thresholdId != 0 && g_threshold.id != 0 &&
            annotation.thresholdId != g_threshold.id) continue;
        ThresholdFrame frame;
        if (!buildThresholdFrame(view, frame) || frame.hull.empty()) continue;
        int minX = view.area.right, maxX = view.area.left;
        int minY = view.area.bottom;
        for (const ThresholdHandlePoint& point : frame.hull) {
          POINT screen{};
          if (!thresholdPointScreen(view, point, screen)) continue;
          minX = std::min(minX, static_cast<int>(screen.x));
          maxX = std::max(maxX, static_cast<int>(screen.x));
          minY = std::min(minY, static_cast<int>(screen.y));
        }
        if (maxX < minX) continue;
        int labelX = std::min<int>(minX, std::max<int>(view.area.left + 4, view.area.right - 24));
        int labelY = std::max<int>(view.area.top + 4, minY - 20);
        drawMeasurementBadge(dc, static_cast<int>(index) + 1, labelX, labelY,
                             RGB(255, 120, 120));
        if (pane == g_activePane || annotation.pane == pane) {
          g_thresholdLabelRect = RECT{labelX, labelY, labelX + 24, labelY + 18};
        }
        break;
      }
    }
    }
    g_thresholdActive = savedThreshold;
    g_thrDbgPane = -1;
    RestoreDC(dc, saved);
  }
  if (overlayActivePane >= 0 && overlayActivePane < kMaxPanes) {
    loadPane(overlayActivePane);
  }
  SelectObject(dc, oldBrush);
  SelectObject(dc, oldPen);
  DeleteObject(contourPen);
  DeleteObject(pen);
}

// Число с заданным количеством знаков; объявлено здесь, потому что панель
// гистограммы рисуется раньше определения fmtNumber.
std::wstring fmtNumber(double value, int digits);

// Последнее измерение на активной панели, у которого есть распределение.
const Annotation* histogramAnnotation() {
  for (auto it = g_annotations.rbegin(); it != g_annotations.rend(); ++it) {
    if (it->pane != g_activePane) continue;
    if (it->histogram.valid()) return &(*it);
  }
  return nullptr;
}

// Гистограмма значений ROI/VOI. Столбик — доля от самой населённой корзины,
// а не абсолютный счёт: иначе большое ROI рисовалось бы высокими столбиками
// только за счёт размера. Ось подписана минимумом и максимумом области в тех
// же единицах, что и подпись измерения (для ПЭТ это SUV).
void drawHistogramPanel(HDC dc, int width, int height) {
  // Счётчик обнуляется всегда, в том числе когда панель выключена: иначе
  // проверка «без H столбиков нет» видит значение прошлого вызова.
  g_state.histogramBarsDrawn = 0;
  if (!g_state.histogramVisible) return;
  const RECT pane = paneRect(g_activePane, width, height);
  const int paneWidth = pane.right - pane.left;
  const int paneHeight = pane.bottom - pane.top;
  if (paneWidth < 260 || paneHeight < 190) return;

  const int boxWidth = std::min(330, paneWidth - 24);
  const int boxHeight = 148;
  const int left = pane.right - boxWidth - 12;
  const int top = pane.bottom - boxHeight - 34;
  RECT box{left, top, left + boxWidth, top + boxHeight};

  HBRUSH background = CreateSolidBrush(RGB(18, 24, 36));
  FillRect(dc, &box, background);
  DeleteObject(background);
  HPEN border = CreatePen(PS_SOLID, 1, RGB(96, 110, 132));
  HGDIOBJ oldPen = SelectObject(dc, border);
  HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
  Rectangle(dc, box.left, box.top, box.right, box.bottom);
  SelectObject(dc, oldBrush);
  SelectObject(dc, oldPen);
  DeleteObject(border);

  SetTextColor(dc, RGB(210, 218, 230));
  const Annotation* annotation = histogramAnnotation();
  if (annotation == nullptr) {
    // Пустая панель объясняет, чего не хватает: иначе H выглядит сломанной.
    const std::wstring hint = L"гистограмма: нет ROI/VOI на этой панели";
    TextOutW(dc, box.left + 8, box.top + 8, hint.c_str(), static_cast<int>(hint.size()));
    return;
  }

  const pet::ValueHistogram& hist = annotation->histogram;
  const std::wstring title =
      annotation->histogramTitle.empty() ? L"гистограмма" : annotation->histogramTitle;
  TextOutW(dc, box.left + 8, box.top + 6, title.c_str(), static_cast<int>(title.size()));

  const int plotLeft = box.left + 10;
  const int plotRight = box.right - 10;
  const int plotTop = box.top + 26;
  const int plotBottom = box.bottom - 26;
  const int plotWidth = plotRight - plotLeft;
  const int plotHeight = plotBottom - plotTop;
  if (plotWidth <= 0 || plotHeight <= 0) return;

  std::uint32_t peakCount = 1;
  std::uint64_t total = 0;
  for (std::uint32_t count : hist.counts) {
    peakCount = std::max(peakCount, count);
    total += count;
  }

  HBRUSH bar = CreateSolidBrush(RGB(236, 168, 64));
  for (int i = 0; i < hist.bins; ++i) {
    const int barLeft = plotLeft + plotWidth * i / hist.bins;
    const int barRight = plotLeft + plotWidth * (i + 1) / hist.bins - 1;
    const int barHeight = static_cast<int>(
        static_cast<double>(hist.counts[static_cast<std::size_t>(i)]) / peakCount * plotHeight);
    if (barHeight <= 0) continue;
    RECT rect{barLeft, plotBottom - barHeight, std::max(barRight, barLeft + 1), plotBottom};
    FillRect(dc, &rect, bar);
    ++g_state.histogramBarsDrawn;
  }
  DeleteObject(bar);

  // Подпись оси: диапазон значений области. Для ПЭТ — SUV с двумя знаками,
  // для КТ — целые пиксельные значения.
  const bool petUnits = annotation->histogramTitle.find(L"ПЭТ") != std::wstring::npos;
  // NIfTI-карты дробные (z-оценки, SUV) — им два знака, КТ/МР остаются целыми.
  const int digits = petUnits || g_state.series.modality == "NIfTI" ? 2 : 0;
  SetTextColor(dc, RGB(170, 182, 200));
  const std::wstring low = fmtNumber(hist.low, digits);
  TextOutW(dc, plotLeft, plotBottom + 5, low.c_str(), static_cast<int>(low.size()));
  const std::wstring high = fmtNumber(hist.high, digits);
  SIZE highSize{};
  GetTextExtentPoint32W(dc, high.c_str(), static_cast<int>(high.size()), &highSize);
  TextOutW(dc, plotRight - highSize.cx, plotBottom + 5, high.c_str(),
           static_cast<int>(high.size()));
  const std::wstring countText = L"n " + std::to_wstring(total);
  SIZE countSize{};
  GetTextExtentPoint32W(dc, countText.c_str(), static_cast<int>(countText.size()), &countSize);
  TextOutW(dc, box.left + (boxWidth - countSize.cx) / 2, plotBottom + 5, countText.c_str(),
           static_cast<int>(countText.size()));
}


bool seriesPanelEffectiveVisible() {
  ensureWorkspaceInit();
  // Модульные вкладки (Коррегистрация и др.) полностью изолированы от панели серий.
  return g_seriesPanel.visible && g_activeTab == 0;
}

bool seriesPanelHit(int x, int y) {
  if (!seriesPanelEffectiveVisible()) return false;
  POINT point{x, y};
  return PtInRect(&g_seriesPanel.bounds, point) != FALSE;
}

int seriesPanelRowAt(int x, int y) {
  if (!seriesPanelEffectiveVisible()) return -1;
  POINT point{x, y};
  for (std::size_t i = 0; i < g_seriesPanel.rows.size(); ++i) {
    if (PtInRect(&g_seriesPanel.rows[i], point)) return static_cast<int>(i);
  }
  return -1;
}

std::wstring seriesShort(const std::wstring& text, int limit) {
  if (static_cast<int>(text.size()) <= limit) return text;
  return text.substr(0, static_cast<std::size_t>(limit)) + L"\u2026";
}

// Панель серий рисуется в общей оверлейной DIB: цветовой ключ (пурпурный)
// уже залит в drawOverlay, поэтому свои прямоугольники кладём непрозрачно.
// t89u: значок «ПОВЕРХ» у строки серии — только пока эта серия действительно
// наложена и видна хотя бы в одном окне. Раньше g_seriesPanel.fusion не
// сбрасывался при выключении фьюжна (кнопка «Фьюжн») и при замене серии в
// окне, и значок оставался висеть.
bool seriesShownAsFusion(int index) {
  if (index < 0 || index >= static_cast<int>(g_seriesPanel.records.size())) return false;
  if (g_vol3d.visible) return false;
  std::string uid = scanUidForRecord(g_seriesPanel.records[static_cast<std::size_t>(index)].uid);
  if (uid.empty()) uid = g_seriesPanel.records[static_cast<std::size_t>(index)].uid;
  for (int pane = 0; pane < g_layout && pane < kMaxPanes; ++pane) {
    const int layer = g_panes[pane].layer;
    if (layer == 0 || layer == 2) continue;  // окно показывает только основу / пусто
    bool loaded = false;
    bool visible = false;
    const std::string* fusionUid = nullptr;
    if (g_paneSeries[pane].loaded) {
      // Своя серия окна: активная лежит в g_state, остальные — в слотах.
      if (pane == g_activeSeriesPane) {
        loaded = g_state.fusionLoaded;
        visible = g_state.fusionVisible;
        fusionUid = &g_state.fusionSeries.seriesInstanceUid;
      } else {
        loaded = g_paneFusion[pane].loaded;
        visible = g_paneFusion[pane].visible;
        fusionUid = &g_paneFusion[pane].series.seriesInstanceUid;
      }
    } else if (g_activeSeriesPane < 0) {
      // Общая серия сейчас в g_state.
      loaded = g_state.fusionLoaded;
      visible = g_state.fusionVisible;
      fusionUid = &g_state.fusionSeries.seriesInstanceUid;
    } else {
      // Общая серия припаркована в слоте окна, чья своя серия сейчас в g_state.
      loaded = g_paneFusion[g_activeSeriesPane].loaded;
      visible = g_paneFusion[g_activeSeriesPane].visible;
      fusionUid = &g_paneFusion[g_activeSeriesPane].series.seriesInstanceUid;
    }
    if (!loaded || !visible || fusionUid == nullptr) continue;
    if (*fusionUid == uid) return true;
    if (seriesPanelIndex(*fusionUid) == index) return true;
  }
  return false;
}

void drawSeriesPanel(HDC dc, int width, int height) {
  if (!seriesPanelEffectiveVisible()) return;
  g_seriesPanel.rows.assign(g_seriesPanel.records.size(), RECT{0, 0, 0, 0});
  g_seriesPanel.bounds = RECT{0, 0, 0, 0};
  g_seriesPanel.closeRect = RECT{0, 0, 0, 0};
  if (!seriesPanelEffectiveVisible() || width < kSeriesPanelWidth + 140 ||
      height - kPanelHeight < 170) {
    return;
  }
  const RECT box{0, contentTopY(), kSeriesPanelWidth, height};
  g_seriesPanel.bounds = box;
  // Текст не должен выходить за панель: за её краем лежит цветовой ключ
  // оверлея, и ClearType-сглаживание давало пурпурный ореол вокруг букв.
  const int savedDc = SaveDC(dc);
  IntersectClipRect(dc, box.left, box.top, box.right, box.bottom);
  HBRUSH background = CreateSolidBrush(ui_tokens::kSurfaceElevated);
  FillRect(dc, &box, background);
  DeleteObject(background);
  HPEN edge = CreatePen(PS_SOLID, 1, ui_tokens::kBorderHairline);
  HGDIOBJ oldPen = SelectObject(dc, edge);
  MoveToEx(dc, box.right - 1, box.top, nullptr);
  LineTo(dc, box.right - 1, box.bottom);
  SelectObject(dc, oldPen);
  DeleteObject(edge);

  SetTextColor(dc, ui_tokens::kTextPrimary);
  const std::wstring header = std::wstring(L"Серии: ") +
                              std::to_wstring(g_seriesPanel.records.size());
  TextOutW(dc, box.left + 10, box.top + 8, header.c_str(), static_cast<int>(header.size()));
  const RECT close{box.right - 28, box.top + 5, box.right - 8, box.top + 25};
  g_seriesPanel.closeRect = close;
  ui_tokens::drawRoundedBox(dc, close, 5, ui_tokens::kSurfacePill, ui_tokens::kBorderSubtle, 1);
  SetTextColor(dc, ui_tokens::kTextSecondary);
  RECT closeText = close;
  DrawTextW(dc, L"×", -1, &closeText, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  SetTextColor(dc, ui_tokens::kTextMuted);
  const std::wstring hint = L"клик — открыть";
  TextOutW(dc, box.left + 10, box.top + 28, hint.c_str(), static_cast<int>(hint.size()));
  const std::wstring hint2 = L"ПКМ / тянуть — поверх";
  TextOutW(dc, box.left + 10, box.top + 44, hint2.c_str(), static_cast<int>(hint2.size()));

  const int listTop = box.top + 66;

  struct SeriesVisualItem {
    bool header = false;
    int seriesIndex = -1;
    std::wstring title;
    std::wstring subtitle;
  };
  std::vector<SeriesVisualItem> visuals;
  {
    std::vector<std::string> order;
    std::map<std::string, std::vector<int>> groups;
    for (int i = 0; i < static_cast<int>(g_seriesPanel.records.size()); ++i) {
      const pet::SeriesRecord& record = g_seriesPanel.records[static_cast<std::size_t>(i)];
      std::string key = record.studyUid;
      if (key.empty()) {
        key = record.patientName + "|" + record.studyDate + "|" + record.studyDescription;
      }
      if (key.empty()) key = "__study_" + std::to_string(i);
      if (groups.find(key) == groups.end()) order.push_back(key);
      groups[key].push_back(i);
    }
    const bool multiStudy = order.size() > 1;
    for (const std::string& key : order) {
      const std::vector<int>& indices = groups[key];
      if (indices.empty()) continue;
      if (multiStudy || order.size() == 1) {
        const pet::SeriesRecord& first =
            g_seriesPanel.records[static_cast<std::size_t>(indices.front())];
        SeriesVisualItem header;
        header.header = true;
        std::string name = first.patientName;
        for (char& c : name) if (c == '^') c = ' ';
        std::wstring title = name.empty() ? L"Исследование" : widen(name);
        std::wstring subtitle;
        if (first.studyDate.size() >= 8) {
          subtitle = widen(first.studyDate.substr(6, 2) + "." + first.studyDate.substr(4, 2) +
                           "." + first.studyDate.substr(0, 4));
        } else if (!first.studyDate.empty()) {
          subtitle = widen(first.studyDate);
        }
        if (!first.studyDescription.empty()) {
          if (!subtitle.empty()) subtitle += L"  ·  ";
          subtitle += widen(first.studyDescription);
        }
        header.title = title;
        header.subtitle = subtitle;
        // Заголовок показываем всегда при >1 исследовании; при одном — компактно тоже,
        // чтобы группы из ПАКС «добавить» были узнаваемы сразу.
        if (multiStudy) visuals.push_back(std::move(header));
      }
      for (int index : indices) {
        SeriesVisualItem item;
        item.seriesIndex = index;
        visuals.push_back(std::move(item));
      }
    }
  }

  int totalHeight = 0;
  for (const SeriesVisualItem& item : visuals) {
    totalHeight += item.header ? kSeriesHeaderHeight : kSeriesRowHeight;
  }
  const int viewHeight = std::max(1, static_cast<int>(box.bottom) - listTop - 8);
  const int maxScrollPx = std::max(0, totalHeight - viewHeight);
  // scroll — в «рядах» высоты kSeriesRowHeight. Не перезаписываем его через
  // scrollPx/rowHeight: целочисленное деление у края давало скачок/мерцание.
  const int maxScrollRows =
      maxScrollPx <= 0 ? 0 : (maxScrollPx + kSeriesRowHeight - 1) / kSeriesRowHeight;
  g_seriesPanel.scroll = std::clamp(g_seriesPanel.scroll, 0, maxScrollRows);
  const int scrollPx = std::min(g_seriesPanel.scroll * kSeriesRowHeight, maxScrollPx);

  int y = listTop - scrollPx;
  for (const SeriesVisualItem& item : visuals) {
    const int itemH = item.header ? kSeriesHeaderHeight : kSeriesRowHeight;
    const int top = y;
    const int bottom = y + itemH - (item.header ? 2 : 3);
    y += itemH;
    if (bottom <= listTop || top >= box.bottom - 4) continue;

    if (item.header) {
      RECT row{box.left + 6, std::max(top, listTop), box.right - 8, bottom - 1};
      ui_tokens::drawRoundedBox(dc, row, 6, ui_tokens::kSurfacePill, ui_tokens::kBorderSubtle, 1);
      SetTextColor(dc, ui_tokens::kTextPrimary);
      RECT titleRect{row.left + 8, row.top + 2, row.right - 6, row.top + 18};
      DrawTextW(dc, item.title.c_str(), -1, &titleRect,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
      if (!item.subtitle.empty()) {
        SetTextColor(dc, ui_tokens::kTextSecondary);
        RECT subRect{row.left + 8, row.top + 16, row.right - 6, row.bottom - 1};
        DrawTextW(dc, item.subtitle.c_str(), -1, &subRect,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
      }
      continue;
    }

    const int index = item.seriesIndex;
    if (index < 0 || index >= static_cast<int>(g_seriesPanel.records.size())) continue;
    const RECT row{box.left + 6, top + 1, box.right - 8, bottom - 1};
    g_seriesPanel.rows[static_cast<std::size_t>(index)] = row;
    const bool selected = index == g_seriesPanel.selected;
    const bool fused = seriesShownAsFusion(index);
    const bool hovered = index == g_seriesPanel.hover || index == g_seriesPanel.drag;
    const COLORREF fill = selected
                              ? ui_tokens::kAccentActiveFill
                              : (hovered ? ui_tokens::kSurfaceHover : ui_tokens::kSurfaceCard);
    const COLORREF borderCol = selected
                                   ? ui_tokens::kAccent
                                   : (hovered ? ui_tokens::kBorderHover : ui_tokens::kBorderSubtle);
    ui_tokens::drawRoundedBox(dc, row, 7, fill, borderCol, 1);
    if (selected) {
      // Crisp 2px left ice-cyan accent bar on selected series card.
      RECT bar{row.left + 1, row.top + 6, row.left + 3, row.bottom - 6};
      HBRUSH acc = CreateSolidBrush(ui_tokens::kAccent);
      FillRect(dc, &bar, acc);
      DeleteObject(acc);
    }

    if (index < static_cast<int>(g_seriesPanel.thumbs.size()) &&
        !g_seriesPanel.thumbs[static_cast<std::size_t>(index)].empty()) {
      BITMAPINFO info{};
      info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
      info.bmiHeader.biWidth = kSeriesThumb;
      info.bmiHeader.biHeight = kSeriesThumb;
      info.bmiHeader.biPlanes = 1;
      info.bmiHeader.biBitCount = 24;
      info.bmiHeader.biCompression = BI_RGB;
      const auto& thumb = g_seriesPanel.thumbs[static_cast<std::size_t>(index)];
      const int stride = ((kSeriesThumb * 3 + 3) / 4) * 4;
      std::vector<std::uint8_t> packed(static_cast<std::size_t>(stride) * kSeriesThumb, 16);
      if (thumb.size() >= static_cast<std::size_t>(kSeriesThumb) * kSeriesThumb * 3) {
        for (int yy = 0; yy < kSeriesThumb; ++yy) {
          std::memcpy(packed.data() + static_cast<std::size_t>(yy) * stride,
                      thumb.data() + static_cast<std::size_t>(yy) * kSeriesThumb * 3,
                      static_cast<std::size_t>(kSeriesThumb) * 3);
        }
      }
      StretchDIBits(dc, row.left + 6, row.top + 6, kSeriesThumb, kSeriesThumb, 0, 0,
                    kSeriesThumb, kSeriesThumb, packed.data(), &info,
                    DIB_RGB_COLORS, SRCCOPY);
    } else {
      HBRUSH empty = CreateSolidBrush(RGB(12, 14, 18));
      RECT placeholder{row.left + 6, row.top + 6, row.left + 6 + kSeriesThumb,
                       row.top + 6 + kSeriesThumb};
      FillRect(dc, &placeholder, empty);
      DeleteObject(empty);
    }

    const pet::SeriesRecord& record = g_seriesPanel.records[static_cast<std::size_t>(index)];
    const std::wstring descLine =
        record.description.empty() ? widen(record.uid) : widen(record.description);
    std::wstring metaLine =
        (record.modality.empty() ? std::wstring(L"DICOM") : widen(record.modality)) + L" · " +
        std::to_wstring(record.sliceCount) + L" ср.";
    if (!record.seriesNumber.empty()) metaLine += L" · #" + widen(record.seriesNumber);
    const int textLeft = row.left + 60;
    const int textRight = fused ? row.right - 64 : row.right - 8;
    RECT line{textLeft, row.top + 8, std::max(textLeft + 8, textRight), row.top + 26};
    SetTextColor(dc, ui_tokens::kTextPrimary);
    DrawTextW(dc, descLine.c_str(), -1, &line, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    line.top = row.top + 28;
    line.bottom = row.top + 46;
    line.right = row.right - 8;
    SetTextColor(dc, selected ? ui_tokens::kAccentBright : ui_tokens::kTextSecondary);
    DrawTextW(dc, metaLine.c_str(), -1, &line, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (fused) {
      RECT marker{row.right - 60, row.top + 7, row.right - 6, row.top + 23};
      ui_tokens::drawRoundedBox(dc, marker, 5, ui_tokens::kAmberFill, ui_tokens::kAmberRing, 1);
      SetTextColor(dc, ui_tokens::kTint3d);
      DrawTextW(dc, L"ПОВЕРХ", 6, &marker, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
  }

  if (maxScrollPx > 0) {
    const int trackTop = listTop;
    const int trackHeight = static_cast<int>(box.bottom) - listTop - 8;
    const int thumbHeight = std::max(18, trackHeight * viewHeight / std::max(totalHeight, 1));
    const int thumbTop =
        trackTop + (trackHeight - thumbHeight) * scrollPx / std::max(maxScrollPx, 1);
    HBRUSH bar = CreateSolidBrush(RGB(84, 96, 116));
    RECT marker{kSeriesPanelWidth - 5, thumbTop, kSeriesPanelWidth - 2, thumbTop + thumbHeight};
    FillRect(dc, &marker, bar);
    DeleteObject(bar);
  }
  if (!g_seriesPanel.error.empty()) {
    SetTextColor(dc, RGB(236, 150, 120));
    const std::wstring message = seriesShort(widen(g_seriesPanel.error), 28);
    TextOutW(dc, box.left + 10, box.bottom - 24, message.c_str(),
             static_cast<int>(message.size()));
  }
  RestoreDC(dc, savedDc);
  // Призрак и подсветка цели рисуются уже без отсечения по сайдбару: иначе
  // подпись остаётся в списке и «не держится» под курсором над кадром.
  if (g_seriesPanel.drag >= 0 && g_seriesPanel.dragMoved &&
      g_seriesPanel.drag < static_cast<int>(g_seriesPanel.records.size())) {
    const int target = paneAt(g_seriesPanel.dragPos.x, g_seriesPanel.dragPos.y);
    if (target >= 0) {
      const RECT area = paneRect(target, width, height);
      HPEN pen = CreatePen(PS_SOLID, 3, RGB(96, 186, 255));
      HGDIOBJ oldPen = SelectObject(dc, pen);
      HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
      Rectangle(dc, area.left + 2, area.top + 2, area.right - 2, area.bottom - 2);
      SelectObject(dc, oldBrush);
      SelectObject(dc, oldPen);
      DeleteObject(pen);
    }
    const pet::SeriesRecord& dragged =
        g_seriesPanel.records[static_cast<std::size_t>(g_seriesPanel.drag)];
    std::wstring label = dragged.modality.empty() ? L"DICOM" : widen(dragged.modality);
    label += L" · " + std::to_wstring(dragged.sliceCount);
    if (!dragged.description.empty()) label += L" · " + widen(dragged.description);
    if (label.size() > 42) label = label.substr(0, 41) + L"\u2026";
    SIZE labelSize{};
    GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &labelSize);
    int left = g_seriesPanel.dragPos.x + 14;
    int top = g_seriesPanel.dragPos.y + 16;
    const int chipWidth = static_cast<int>(labelSize.cx) + 16;
    const int chipHeight = 24;
    if (left + chipWidth > width - 4) left = g_seriesPanel.dragPos.x - chipWidth - 8;
    if (top + chipHeight > height - 4) top = g_seriesPanel.dragPos.y - chipHeight - 8;
    if (left < 2) left = 2;
    if (top < 2) top = 2;
    RECT rect{left, top, left + chipWidth, top + chipHeight};
    ui_tokens::drawRoundedBox(dc, rect, 6, ui_tokens::kAccentActiveFill, ui_tokens::kAccent, 1);
    SetTextColor(dc, ui_tokens::kTextPrimary);
    TextOutW(dc, left + 8, top + 4, label.c_str(), static_cast<int>(label.size()));
  }
}

}  // namespace (включаемые заголовки std не должны попадать в анонимный)
#include "map_overlay.hpp"
#include "module_result_tab.hpp"
#include "nifti_open.hpp"
#include "pacs_panel.hpp"
#include "pacs_dialog.hpp"
#include "mpr_window.hpp"

bool coregPanesLinked(int a, int b) {
  // Связь корегистрации действует только на вкладке «Коррегистрация» —
  // иначе после возврата в «Просмотр» окна там ложно синхронизировались.
  ensureWorkspaceInit();
  if (g_activeTab < 0 || g_activeTab >= static_cast<int>(g_tabs.size()) ||
      g_tabs[static_cast<std::size_t>(g_activeTab)].id != L"coreg")
    return false;
  if (!g_coreg.linkActive) return false;
  if ((a == g_coreg.fixedPane && b == g_coreg.movingPane) ||
      (a == g_coreg.movingPane && b == g_coreg.fixedPane))
    return true;
  // Окно разницы (subtractDisplayPane) синхронизируется с Новым и Старым.
  if (g_coreg.subtractDisplayPane >= 0) {
    const int d = g_coreg.subtractDisplayPane;
    if (a == d || b == d) {
      if (a == g_coreg.fixedPane || b == g_coreg.fixedPane || a == g_coreg.movingPane ||
          b == g_coreg.movingPane || a == d || b == d)
        return true;
    }
  }
  return false;
}

// Переводит точку mm из системы fromPane в систему toPane через корегистрацию.
void mapMmThroughCoregLink(int fromPane, int toPane, double mm[3]) {
  if (!coregPanesLinked(fromPane, toPane)) return;
  // Когда корегистрация активна, синхронизируем окна строго через linkParams +
  // linkCenter — те же, что использует карта вычитания. Раньше samePatientSpace
  // возвращал true для любых двух мозгов одного пациента (даже со сдвигом 30 мм)
  // и срывал синхрон между Новым и Старым, пока Разница была совмещена.
  if (g_coreg.subtractDisplayPane >= 0) {
    const int d = g_coreg.subtractDisplayPane;
    // Diff pane shares New (fixed) patient space — identity with fixed.
    if ((fromPane == g_coreg.fixedPane && toPane == d) ||
        (fromPane == d && toPane == g_coreg.fixedPane)) {
      return;
    }
    if (fromPane == g_coreg.movingPane && toPane == d) {
      pet::applyInverseFusionRigid(g_coreg.linkParams, g_coreg.linkCenter, mm);
      return;
    }
    if (fromPane == d && toPane == g_coreg.movingPane) {
      pet::applyFusionRigid(g_coreg.linkParams, g_coreg.linkCenter, mm);
      return;
    }
  }
  if (fromPane == g_coreg.fixedPane && toPane == g_coreg.movingPane) {
    pet::applyFusionRigid(g_coreg.linkParams, g_coreg.linkCenter, mm);
  } else if (fromPane == g_coreg.movingPane && toPane == g_coreg.fixedPane) {
    pet::applyInverseFusionRigid(g_coreg.linkParams, g_coreg.linkCenter, mm);
  }
}

void syncPanesToCursorMm(const double mm[3]) {
  bool anySliceChanged = false;
  for (int i = 0; i < 3; ++i) g_cursor3d.mm[i] = mm[i];
  g_cursor3d.visible = true;
  g_cursor3d.sourcePane = g_activePane;
  for (int i = 0; i < g_layout && i < kMaxPanes; ++i) {
    Pane& target = g_panes[i];
    if (i == g_activePane) storePane(i);
    const PaneGeom geom = geomForPane(i);
    if (!geom.ok) continue;
    double point[3] = {mm[0], mm[1], mm[2]};
    if (g_activePane >= 0 && coregPanesLinked(g_activePane, i)) {
      mapMmThroughCoregLink(g_activePane, i, point);
    }
    double voxel[3] = {0, 0, 0};
    gridCoords(gridFromGeom(geom), point, voxel);
    const int previousIndex = target.viewMode == 0 ? target.sliceIndex : target.mprIndex;
    if (target.viewMode >= 1 && target.viewMode <= 3) {
      const MprAxes axes = mprAxes(*geom.series, target.viewMode);
      const int limit = std::max(axisSizeOf(axes.fixedAxis, geom) - 1, 0);
      target.mprIndex = std::clamp(static_cast<int>(std::llround(voxel[axes.fixedAxis])), 0, limit);
    } else if (target.viewMode == 0) {
      target.sliceIndex = (geom.series && !geom.series->slices.empty())
                              ? pet::closestSliceIndexByPositionMm(*geom.series, point)
                              : std::clamp(static_cast<int>(std::llround(voxel[2])), 0,
                                           std::max(geom.depth - 1, 0));
    }
    // Пересчитываем панель только если её срез действительно сместился:
    // панели, чья плоскость не изменилась, брать из кэша кадра.
    const int nextIndex = target.viewMode == 0 ? target.sliceIndex : target.mprIndex;
    if (nextIndex != previousIndex) {
      g_paneDirty[i] = true;
      anySliceChanged = true;
    }
  }
  if (g_activePane >= 0 && g_activePane < kMaxPanes) {
    g_state.sliceIndex = g_panes[g_activePane].sliceIndex;
    g_state.mprIndex = g_panes[g_activePane].mprIndex;
  }
  // sliceDirty помечает активную панель грязной и заставляет пересчитать её
  // срез. Движение перекрестия внутри той же плоскости срез не меняет, поэтому
  // активную панель тогда не трогаем: перекрестие на ней обновит оверлей.
  if (anySliceChanged) g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}



#include "module_install.hpp"
#include "tools_panel.hpp"
PacsPanel g_pacsPanel;  // определение: используется и панелью, и PACS-UI
ToolsPanel g_toolsPanel;
namespace {

void drawPatientCards(HDC dc, int width, int height);

// Отпечаток слоя измерений: без него GDI заливало всё окно и выгружало
// полноэкранную текстуру каждый кадр — в 4 окнах это съедало весь FPS,
// особенно под Wine. Теперь оверлей перерисовывается только при изменениях.
// Прототипы функций, определённых ниже: popup и 3D-курсор рисуются до них.

// Иконка панели для пункта меню измерений (те же маски, что на тулбаре).
int measureMenuIconAction(int command) {
  switch (command) {
    case kMenuMeasureRuler: return kActionRuler;
    case kMenuMeasureRoi: return kActionRoi;
    case kMenuMeasureVoi: return kActionVoi;
    case kMenuMeasureThreshold: return kActionThreshold;
    case kMenuMeasureArea: return kActionArea;
    case kMenuMeasureAngle: return kActionAngle;
    case kMenuMeasureArrow: return kActionArrow;
    case kMenuMeasurePencil: return kActionPencil;
    case kMenuMeasureClear: return kActionClear;
    default: return -1;
  }
}

void drawUiMenu(HDC dc, int width, int height) {
  (void)height;
  UiMenu& menu = g_uiMenu;
  if (!menu.visible || menu.items.empty()) return;
  const bool iconStrip = menu.kind == 2;
  ui_tokens::drawRoundedBox(dc, menu.bounds, 8, ui_tokens::kSurfaceElevated,
                            ui_tokens::kBorderHairline, 1);
  SetBkMode(dc, TRANSPARENT);
  for (std::size_t i = 0; i < menu.items.size(); ++i) {
    const UiMenuItem& item = menu.items[i];
    if (static_cast<int>(i) == menu.hover) {
      ui_tokens::drawRoundedBox(dc, item.rect, 6, ui_tokens::kAccentActiveFill,
                                ui_tokens::kAccent, 1);
    }
    if (iconStrip) {
      const int iconAction = measureMenuIconAction(item.command);
      if (iconAction >= 0) {
        // Иконка по центру квадратной ячейки.
        const int side = 24;
        RECT iconRect{(item.rect.left + item.rect.right - side) / 2,
                      (item.rect.top + item.rect.bottom - side) / 2,
                      (item.rect.left + item.rect.right + side) / 2,
                      (item.rect.top + item.rect.bottom + side) / 2};
        drawIcon(dc, iconRect, iconAction,
                 static_cast<int>(i) == menu.hover ? RGB(255, 255, 255) : RGB(200, 212, 232));
      }
      continue;
    }
    SetTextColor(dc, static_cast<int>(i) == menu.hover ? RGB(255, 255, 255)
                                                       : RGB(220, 228, 240));
    RECT text = item.rect;
    text.left += 10;
    DrawTextW(dc, item.label.c_str(), -1, &text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  }
  // Подсказка к иконке: всплывает под ней, пока курсор наведён.
  if (iconStrip && menu.hover >= 0 &&
      menu.hover < static_cast<int>(menu.items.size())) {
    const UiMenuItem& hovered = menu.items[static_cast<std::size_t>(menu.hover)];
    const std::wstring& label = hovered.label;
    SIZE size{};
    GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &size);
    const int boxWidth = size.cx + 18;
    const int boxHeight = size.cy + 10;
    int left = hovered.rect.left;
    if (left + boxWidth > width - 4) left = std::max(width - boxWidth - 4, 4);
    const RECT tip{left, menu.bounds.bottom + 4, left + boxWidth, menu.bounds.bottom + 4 + boxHeight};
    ui_tokens::drawRoundedBox(dc, tip, 6, ui_tokens::kSurfaceHudPill,
                              ui_tokens::kBorderHairline, 1);
    SetTextColor(dc, ui_tokens::kTextPrimary);
    DrawTextW(dc, label.c_str(), -1, const_cast<RECT*>(&tip), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  }
}

bool uiMenuHover(int x, int y) {
  UiMenu& menu = g_uiMenu;
  if (!menu.visible) return false;
  int hover = -1;
  for (std::size_t i = 0; i < menu.items.size(); ++i) {
    POINT point{x, y};
    if (PtInRect(&menu.items[i].rect, point) != FALSE) {
      hover = static_cast<int>(i);
      break;
    }
  }
  if (hover != menu.hover) {
    menu.hover = hover;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
  }
  POINT point{x, y};
  return PtInRect(&menu.bounds, point) != FALSE;
}

bool uiMenuClick(int x, int y) {
  UiMenu& menu = g_uiMenu;
  if (!menu.visible) return false;
  POINT point{x, y};
  if (PtInRect(&menu.bounds, point) == FALSE) {
    const bool overToolbar = y >= 0 && y < kPanelHeight;
    menu.visible = false;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    return !overToolbar;
  }
  for (std::size_t i = 0; i < menu.items.size(); ++i) {
    if (PtInRect(&menu.items[i].rect, point) == FALSE) continue;
    const int command = menu.items[i].command;
    menu.visible = false;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    executeMenuCommand(command);
    return true;
  }
  return true;
}

void drawOverlayPass(int width, int height);
bool screenToImage(int pane, double sx, double sy, const PaneScale& scale,
                   double& px, double& py);

// Строка прогресса в углу: видна при любом открытии исследования (папка,
// файл, архив, приём из ПАКС). Рисуется в тот же слой, что и измерения,
// поэтому не конфликтует с D3D-подложкой и видна на всех раскладках.
struct LoadProgressState {
  bool active = false;
  std::wstring label;
  std::size_t done = 0;
  std::size_t total = 0;
  double fraction = -1.0;   // < 0 — показываем «полосу ожидания»
};
LoadProgressState g_loadProgress;
ULONGLONG g_loadProgressPainted = 0;

void beginLoadProgress(const std::wstring& label) {
  g_loadProgress.active = true;
  g_loadProgress.label = label;
  g_loadProgress.done = 0;
  g_loadProgress.total = 0;
  g_loadProgress.fraction = -1.0;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  g_loadProgressPainted = GetTickCount64();
}

void updateLoadProgress(const std::wstring& label, std::size_t done, std::size_t total) {
  g_loadProgress.active = true;
  if (!label.empty()) g_loadProgress.label = label;
  g_loadProgress.done = done;
  g_loadProgress.total = total;
  g_loadProgress.fraction = total > 0 ? static_cast<double>(done) / static_cast<double>(total) : -1.0;
  // Строка прогресса должна перерисовываться и когда её обновляют из
  // обработчика ПАКС-сообщений без других изменений в окне: иначе счётчик
  // «файлов N» замирал до любого действия пользователя.
  if (g_state.window) {
    const ULONGLONG now = GetTickCount64();
    if (now - g_loadProgressPainted > 80) {
      g_loadProgressPainted = now;
      InvalidateRect(g_state.window, nullptr, FALSE);
    }
  }
}

void endLoadProgress() {
  g_loadProgress.active = false;
  g_loadProgress.fraction = -1.0;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

void drawLoadProgress(HDC dc, int width, int height) {
  if (!g_loadProgress.active) return;
  const int boxWidth = 330;
  const int boxHeight = 50;
  RECT box{width - boxWidth - 14, height - boxHeight - 74, width - 14, height - 74};
  if (box.left < 8) box.left = 8;
  HBRUSH fill = CreateSolidBrush(RGB(18, 22, 30));
  HGDIOBJ oldBrush = SelectObject(dc, fill);
  HPEN border = CreatePen(PS_SOLID, 1, RGB(80, 120, 200));
  HGDIOBJ oldPen = SelectObject(dc, border);
  Rectangle(dc, box.left, box.top, box.right, box.bottom);
  SelectObject(dc, oldPen);
  SelectObject(dc, oldBrush);
  DeleteObject(border);
  DeleteObject(fill);

  SetTextColor(dc, RGB(220, 230, 245));
  SetBkMode(dc, TRANSPARENT);
  std::wstring label = g_loadProgress.label;
  RECT textRect{box.left + 10, box.top + 6, box.right - 54, box.top + 24};
  DrawTextW(dc, label.c_str(), -1, &textRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
  wchar_t percent[16] = {0};
  if (g_loadProgress.fraction >= 0.0) {
    std::swprintf(percent, 16, L"%d%%", static_cast<int>(g_loadProgress.fraction * 100.0 + 0.5));
  } else if (g_loadProgress.total > 0) {
    std::swprintf(percent, 16, L"%zu/%zu", g_loadProgress.done, g_loadProgress.total);
  }
  SetTextColor(dc, RGB(150, 176, 210));
  RECT percentRect{box.right - 52, box.top + 6, box.right - 10, box.top + 24};
  DrawTextW(dc, percent, -1, &percentRect, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

  RECT bar{box.left + 10, box.top + 32, box.right - 10, box.top + 40};
  HBRUSH back = CreateSolidBrush(RGB(38, 44, 56));
  FillRect(dc, &bar, back);
  DeleteObject(back);
  double fraction = g_loadProgress.fraction;
  if (fraction < 0.0) {
    // Неопределённый прогресс: бегущий сегмент, чтобы было видно, что работа идёт.
    const double phase = static_cast<double>(GetTickCount64() % 1200) / 1200.0;
    const int span = bar.right - bar.left;
    const int segment = span / 4;
    RECT moving{bar.left + static_cast<int>(phase * (span + segment)) - segment, bar.top,
                bar.left + static_cast<int>(phase * (span + segment)), bar.bottom};
    if (moving.left < bar.left) moving.left = bar.left;
    if (moving.right > bar.right) moving.right = bar.right;
    if (moving.right > moving.left) {
      HBRUSH accent = CreateSolidBrush(RGB(96, 148, 240));
      FillRect(dc, &moving, accent);
      DeleteObject(accent);
    }
  } else {
    RECT filled{bar.left, bar.top,
                bar.left + static_cast<int>((bar.right - bar.left) * fraction + 0.5), bar.bottom};
    if (filled.right > bar.left) {
      HBRUSH accent = CreateSolidBrush(RGB(96, 148, 240));
      FillRect(dc, &filled, accent);
      DeleteObject(accent);
    }
  }
}

// Небольшая плашка на кадре, пока загружена карта (ИА / z-статистика):
// подсказывает текущий порог и даёт кнопки, чтобы менять его мышью, а не
// только клавишами , . (Shift — верхняя отсечка).
void drawMapThresholdChip(HDC dc, int width, int height) {
  g_mapChipRect = RECT{0, 0, 0, 0};
  g_mapThrMinusRect = g_mapThrPlusRect = g_mapUpperMinusRect = g_mapUpperPlusRect =
      RECT{0, 0, 0, 0};
  const MapOverlayState* curMap = currentMapOverlay();
  if (!curMap || !curMap->loaded || !curMap->visible) return;
  if (const ModuleResultTab* mt = activeModuleResultTab()) {
    if (!mt->showMap) return;
  }
  const MapOverlayState& map = *curMap;
  const double upper = map.upper > 0.0 ? map.upper : static_cast<double>(map.volume.maxValue);
  wchar_t line[192];
  swprintf(line, 192, L"Карта %ls: %.2f – %.2f · %.2f см³", widen(map.label).c_str(),
           map.threshold, upper, map.aboveCm3);
  const int left = (seriesPanelEffectiveVisible() && width >= kSeriesPanelWidth + 140)
                       ? kSeriesPanelWidth + 12 : 12;
  const int top = std::max(height - 88, kPanelHeight + 8);
  SIZE size{};
  GetTextExtentPoint32W(dc, line, static_cast<int>(wcslen(line)), &size);
  const int boxWidth = std::max<int>(static_cast<int>(size.cx) + 16, 276);
  g_mapChipRect = RECT{left, top, left + boxWidth, top + 46};
  HBRUSH back = CreateSolidBrush(RGB(24, 30, 42));
  HPEN border = CreatePen(PS_SOLID, 1, RGB(92, 118, 160));
  HGDIOBJ oldBrush = SelectObject(dc, back);
  HGDIOBJ oldPen = SelectObject(dc, border);
  RoundRect(dc, g_mapChipRect.left, g_mapChipRect.top, g_mapChipRect.right,
            g_mapChipRect.bottom, 8, 8);
  SelectObject(dc, oldPen);
  SelectObject(dc, oldBrush);
  DeleteObject(border);
  DeleteObject(back);
  SetTextColor(dc, RGB(225, 232, 244));
  RECT textRect{left + 8, top + 3, left + boxWidth - 6, top + 21};
  DrawTextW(dc, line, -1, &textRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
  struct ChipButton { RECT* rect; const wchar_t* label; };
  int bx = left + 6;
  const int by = top + 23;
  auto button = [&](RECT* rect, const wchar_t* label, int w) {
    *rect = RECT{bx, by, bx + w, by + 19};
    bx += w + 4;
    HBRUSH fill = CreateSolidBrush(RGB(46, 60, 84));
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(110, 140, 186));
    HGDIOBJ ob = SelectObject(dc, fill);
    HGDIOBJ op = SelectObject(dc, pen);
    RoundRect(dc, rect->left, rect->top, rect->right, rect->bottom, 6, 6);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(pen);
    DeleteObject(fill);
    SetTextColor(dc, RGB(230, 238, 250));
    DrawTextW(dc, label, -1, rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  };
  button(&g_mapThrMinusRect, L"порог −", 64);
  button(&g_mapThrPlusRect, L"порог +", 64);
  button(&g_mapUpperMinusRect, L"верх −", 58);
  button(&g_mapUpperPlusRect, L"верх +", 58);
}

std::wstring overlaySignature(int width, int height, bool includeSlice = true) {
  std::wstring s;
  auto add = [&](long long v) { s += std::to_wstring(v); s += L'|'; };
  add(width); add(height);
  add(emptyViewport() ? 1 : 0);
  add(g_loadProgress.active ? 1 : 0);
  add(static_cast<long long>(g_loadProgress.done));
  add(static_cast<long long>(g_loadProgress.total));
  add(static_cast<long long>(g_loadProgress.fraction * 1000.0));
  // Бегущий сегмент неопределённого прогресса рисуется по часам: без
  // тикающего слагаемого подпись кадра не менялась и полоса «замирала».
  if (g_loadProgress.active && g_loadProgress.fraction < 0.0) {
    add(static_cast<long long>((GetTickCount64() / 100) % 10000));
  }
  s += g_loadProgress.label; s += L'|';
  add(g_layoutRows); add(g_layoutCols); add(g_layout); add(g_activePane);
  for (int i = 0; i < g_layout; ++i) {
    add(g_panes[i].layer);
    add(g_panes[i].rotQuarter);
    add(g_panes[i].flipH ? 1 : 0);
    add(g_panes[i].flipV ? 1 : 0);
  }
  add(g_layoutPopup.visible ? 1 : 0); add(g_layoutPopup.hover);
  add(g_uiMenu.visible ? 1 : 0); add(g_uiMenu.kind); add(g_uiMenu.hover);
  add(g_coreg.visible ? 1 : 0); add(g_state.fusionSubtract ? 1 : 0); add(g_coreg.fixedRecord); add(g_coreg.movingRecord); add(g_coreg.applyNeighbor ? 1 : 0); add(g_coreg.neighborReady ? 1 : 0);
  // t74: панель корегистрации живёт в оверлее. Без этих полей клики
  // «-/+ порог», «Настройки», смена палитры и hover не перерисовывали
  // оверлей до любого другого действия — кнопки выглядели «не нажимающимися».
  add(g_coreg.compact ? 1 : 0); add(g_coreg.uiMode); add(g_coreg.busy ? 1 : 0);
  add(g_coreg.chromeHover); add(g_coreg.chromePress);
  add(static_cast<long long>(g_coreg.subtractThreshold * 1000.0));
  add(static_cast<long long>(g_coreg.subtractRange * 100.0));
  add(g_coreg.subtractHud ? 1 : 0); add(g_coreg.withPetFusion ? 1 : 0);
  add(g_coreg.subtractMap); add(g_coreg.subtractDisplayPane);
  add(g_coreg.metricMode); add(g_coreg.subtractMode);
  add(g_coreg.subtractModeUserSet ? 1 : 0); add(g_coreg.subtractSlab);
  add(g_coreg.hasReport ? 1 : 0);
  add(static_cast<long long>(g_coreg.lastReport.scoreAfter * 10000.0));
  add(static_cast<long long>(g_coreg.lastReport.overlapAfter * 1000.0));
  add(g_coreg.revealActive ? 1 : 0);
  add(static_cast<long long>(g_coreg.revealNormX * 1000.0));
  add(static_cast<long long>(g_coreg.revealNormY * 1000.0));
  add(static_cast<long long>(g_coreg.revealSizeFrac * 1000.0));
  add(g_coreg.revealDragging ? 1 : 0);
  add(g_coreg.manualAlignMode ? 1 : 0);
  add(g_coreg.manualDragging ? 1 : 0);
  add(g_coreg.manualRotating ? 1 : 0);
  add(static_cast<long long>(g_coreg.linkParams.translateX * 100.0));
  add(static_cast<long long>(g_coreg.linkParams.translateY * 100.0));
  add(static_cast<long long>(g_coreg.linkParams.translateZ * 100.0));
  add(static_cast<long long>(g_coreg.linkParams.rotateXDeg * 100.0));
  add(static_cast<long long>(g_coreg.linkParams.rotateYDeg * 100.0));
  add(static_cast<long long>(g_coreg.linkParams.rotateZDeg * 100.0));
  add(g_coreg.linkActive ? 1 : 0); add(g_coreg.compareMode ? 1 : 0);
  add(g_coreg.subtractPetsReady ? 1 : 0); add(g_coreg.pendingWorkflow);
  add(g_activeTab); add(static_cast<long long>(g_tabs.size()));
  if (const ModuleResultTab* mt = activeModuleResultTab()) {
    add(mt->showMap ? 1 : 0); add(mt->showMasks ? 1 : 0);
    add(mt->maskFill ? 1 : 0); add(mt->showReportPanel ? 1 : 0);
    add(mt->reportScroll); add(static_cast<long long>(mt->masks.size()));
    add(static_cast<long long>(mt->scalars.size()));
    add(static_cast<long long>(mt->tables.size()));
    add(mt->activeMapIndex); add(static_cast<long long>(mt->maps.size()));
    add(mt->sideBySide ? 1 : 0); add(mt->paneMapIndex[0]); add(mt->paneMapIndex[1]);
    for (int pi = 0; pi < (mt->sideBySide ? 2 : 1); ++pi) {
      if (const MapOverlayState* pm = tabMapForPane(*mt, pi)) {
        add(static_cast<long long>(pm->threshold * 1000.0));
        add(static_cast<long long>(pm->upper * 1000.0));
        add(static_cast<int>(pm->palette));
        add(pm->smooth ? 1 : 0);
        add(static_cast<long long>(pm->opacity * 1000.0));
      }
    }
    add(static_cast<long long>(mt->maskOpacity * 1000.0));
    add(mt->erosionVoxels); add(mt->editTool); add(mt->activeMaskIndex);
    add(mt->brushRadius); add(static_cast<long long>(mt->undoStack.size()));
    add(mt->editRevision); add(mt->hoverBtn); add(mt->postProcModified ? 1 : 0);
    if (mt->editTool != kMaskToolNone && mt->cursorInViewport) {
      add(mt->cursorPos.x); add(mt->cursorPos.y);
    }
    s += mt->statusMsg; s += L'|';
  }
  // t79u: полоска 3D живёт в оверлее — hover/press/режим/пресеты должны её перерисовать.
  add(g_vol3d.visible ? 1 : 0); add(g_vol3d.mode); add(g_vol3d.vrPreset); add(g_vol3d.cinematicSpp);
  add(g_vol3d.mipMap); add(g_vol3d.petPreset);
  add(g_vol3d.chromeHover); add(g_vol3d.chromePress); add(g_vol3d.cinematicQuality);
  add(g_vol3d.autoSpin ? 1 : 0); add(g_vol3d.clipEnabled ? 1 : 0);
  add(g_vol3d.scissorActive ? 1 : 0); add(g_vol3d.lassoActive ? 1 : 0);
  add(static_cast<int>(g_vol3d.lassoScreenPts.size()));
  add(static_cast<int>(g_vol3d.cutMask.ops.size()));
  add(static_cast<int>(g_state.mipYaw)); add(static_cast<int>(g_state.mipPitch));
  add(static_cast<long long>(g_state.windowWidth)); add(static_cast<long long>(g_state.windowLevel));
  s += g_vol3d.status; s += L'|';
  s += g_coreg.status; s += L'|';
  add(g_pacsPanel.visible ? 1 : 0); add(g_pacsPanel.selected); add(g_pacsPanel.target);
  add(g_pacsBusy.load() ? 1 : 0); add(g_pacsSent.load()); add(g_pacsTotal.load());
  s += widen(pacsStatus()); s += L'|';
  add(g_toolsPanel.visible ? 1 : 0); add(g_toolsPanel.selected); add(g_toolsPanel.modulesDirHover ? 1 : 0); add(g_toolsPanel.openResultHover ? 1 : 0);
  // Без этих полей слой не перерисовывался при наведении на «установить» и
  // «удалить»: подсветка и подсказка появлялись только вместе с другим изменением.
  add(g_toolsPanel.installFolderHover ? 1 : 0); add(g_toolsPanel.installZipHover ? 1 : 0);
  add(g_toolsPanel.uninstallHover ? 1 : 0); add(g_toolsPanel.installHover ? 1 : 0);
  add(g_toolsPanel.chromePress);
  add(g_toolsPanel.paramScroll);
  add(g_toolsPanel.paradigmScroll);
  add(g_toolsPanel.listOffset);
  add(g_toolsPanel.draggingParamScroll ? 1 : 0);
  add(g_toolsPanel.draggingParadigmScroll ? 1 : 0);
  add(g_toolsPolling.load() ? 1 : 0);
  add(static_cast<long long>(g_toolsProgress.load() * 1000));
  s += widen(toolsStatus()); s += L'|';
  add(g_seriesPanel.visible ? 1 : 0); add(g_seriesPanel.scroll);
  add(g_seriesPanel.hover); add(g_seriesPanel.drag); add(g_seriesPanel.dragMoved ? 1 : 0);
  add(g_seriesPanel.dragPos.x); add(g_seriesPanel.dragPos.y);
  add(g_seriesPanel.selected); add(g_seriesPanel.fusion);
  add(g_seriesPanel.error.size());
  // t74: содержимое списка серий. Из ПАКС записи приходят порциями, превью
  // досчитываются в tickSeriesThumbs — без этих полей оверлей (список серий,
  // миниатюры, статус) не перерисовывался, пока не изменится что-то другое:
  // обновления «замирали» до любого действия в окне.
  add(static_cast<long long>(g_seriesPanel.records.size()));
  add(static_cast<long long>(g_seriesPanel.thumbs.size()));
  add(static_cast<long long>(g_thumbPending));
  for (const pet::SeriesRecord& rec : g_seriesPanel.records) {
    s += widen(rec.uid); s += L'|';
    s += widen(rec.description); s += L'|';
    s += widen(rec.modality); s += L'|';
    s += widen(rec.patientName); s += L'|';
    s += widen(rec.studyDate); s += L'|';
    s += widen(rec.studyUid); s += L'|';
    add(rec.sliceCount);
    add(static_cast<long long>(rec.files.size()));
    add(static_cast<long long>(rec.previewPath.size()));
  }
  for (const std::vector<std::uint8_t>& thumb : g_seriesPanel.thumbs) {
    add(static_cast<long long>(thumb.size()));
  }
  if (includeSlice) add(g_state.sliceIndex);
  add(g_state.sliceCount);
  // Карта и маска рисуются в оверлее. Порог меняется без смены среза,
  // поэтому без этих полей слой остаётся от прошлого кадра.
  add(g_mapOverlay.loaded ? 1 : 0); add(g_mapOverlay.visible ? 1 : 0);
  add(static_cast<long long>(g_mapOverlay.threshold * 1000.0));
  add(static_cast<long long>(g_mapOverlay.upper * 1000.0));
  add(static_cast<int>(g_mapOverlay.palette));
  add(g_mapOverlay.smooth ? 1 : 0);
  add(static_cast<long long>(g_mapOverlay.opacity * 1000.0));
  s += widen(g_mapOverlay.path); s += L'|';
  add(g_maskOverlay.loaded ? 1 : 0); add(g_maskOverlay.visible ? 1 : 0);
  add(static_cast<long long>(g_maskOverlay.threshold * 1000.0));
  add(static_cast<long long>(g_maskOverlay.upper * 1000.0));
  add(static_cast<long long>(g_maskOverlay.opacity * 1000.0));
  s += widen(g_maskOverlay.path); s += L'|';
  add(static_cast<long long>(g_state.windowWidth / 2.0f));
  add(static_cast<long long>(g_state.windowLevel / 2.0f));
  add(static_cast<long long>(g_state.panX * 1000));
  add(static_cast<long long>(g_state.panY * 1000));
  add(static_cast<long long>(g_state.imageZoom * 1000));
  add(static_cast<int>(g_state.map));
  add(g_state.windowAuto ? 1 : 0);
  add(g_state.fusionLoaded ? 1 : 0); add(g_state.fusionVisible ? 1 : 0);
  add(g_state.suvMode); add(g_state.suv.available ? 1 : 0); add(g_state.suvLbm.available ? 1 : 0);
  // Окно ПЭТ видно на шкале кадра: после средней кнопки подписи обязаны
  // меняться вместе с картинкой.
  add(static_cast<long long>(g_state.fusionParams.lowPercentile * 10.0));
  add(static_cast<long long>(g_state.fusionParams.highPercentile * 10.0));
  add(static_cast<long long>(g_state.fusionParams.thresholdPercentile * 10.0));
  add(g_state.histogramVisible ? 1 : 0);
  add(g_toolDragging ? 1 : 0); add(g_angleDraftActive ? 1 : 0); add(static_cast<int>(g_tool));
  if (g_toolDragging || g_angleDraftActive) {
    add(g_draft.x0); add(g_draft.y0); add(g_draft.x1); add(g_draft.y1);
    add(static_cast<long long>(g_draft.screenPoints.size()));
  }
  add(g_cursor3d.visible ? 1 : 0);
  for (int i = 0; i < 3; ++i) add(static_cast<long long>(g_cursor3d.mm[i] * 100));
  add(g_threshold.valid ? 1 : 0); add(g_threshold.mode); add(g_threshold.percent);
  add(static_cast<long long>(g_threshold.voxels));
  add(static_cast<long long>(g_threshold.threshold * 100));
  add(g_threshold.mask.size());
  add(g_threshold.hasMax ? 1 : 0);
  for (int i = 0; i < 3; ++i) {
    add(static_cast<long long>(g_threshold.centreMm[i] * 100));
    add(static_cast<long long>(g_threshold.sizeMm[i] * 100));
    add(static_cast<long long>(g_threshold.maxMm[i] * 100));
  }
  const pet::VoiBox& tb = g_threshold.box;
  add(tb.x0); add(tb.y0); add(tb.z0); add(tb.x1); add(tb.y1); add(tb.z1);
  add(g_annotations.size());
  for (const Annotation& a : g_annotations) {
    add(a.pane); add(a.tool); add(a.x0); add(a.y0); add(a.x1); add(a.y1);
    add(a.rect ? 1 : 0); add(a.hasVolume ? 1 : 0);
    // t91u/t92u: выделение и пиксели среза (по ним рисуется линейка при правке).
    add(a.selected ? 1 : 0);
    add(static_cast<long long>(a.planeX0 * 10)); add(static_cast<long long>(a.planeY0 * 10));
    add(static_cast<long long>(a.planeX1 * 10)); add(static_cast<long long>(a.planeY1 * 10));
    add(static_cast<long long>(a.planePoints.size()));
    for (int i = 0; i < 3; ++i) {
      add(static_cast<long long>(a.centreMm[i] * 100));
      add(static_cast<long long>(a.sizeMm[i] * 100));
    }
    s += a.text; s += L'|'; s += a.histogramTitle; s += L'|';
  }
  if (g_toolDragging) {
    add(g_draft.pane); add(g_draft.tool);
    add(g_draft.x0); add(g_draft.y0); add(g_draft.x1); add(g_draft.y1);
    add(g_draft.rect ? 1 : 0);
  }
  // Контуры VOI и порог рисуются по индексу среза каждой панели: если их не
  // включить, оверлей «залипает» при листании колесом.
  for (int i = 0; i < g_layout && i < kMaxPanes; ++i) {
    add(g_panes[i].viewMode); add(g_panes[i].mipMode ? 1 : 0);
    if (includeSlice) { add(g_panes[i].sliceIndex); add(g_panes[i].mprIndex); }
    // t89u: значок «ПОВЕРХ» зависит от фьюжна каждого окна.
    add(g_paneFusion[i].loaded ? 1 : 0); add(g_paneFusion[i].visible ? 1 : 0);
    add(g_panes[i].invert ? 1 : 0);
    add(static_cast<int>(g_panes[i].map));
    // Полоса прокрутки и карточка неактивной панели зависят от её серии.
    add(g_paneSeries[i].loaded ? 1 : 0); add(g_paneSeries[i].sliceCount);
    s += widen(g_paneSeries[i].uid); s += L'|';
    s += widen(g_paneSeries[i].series.studyDate); s += L'|';
  }
  if (const ModuleResultTab* mtab = activeModuleResultTab()) {
    add(mtab->showReportPanel ? 1 : 0);
    add(mtab->hoverBtn);
    add(mtab->reportScroll);
    add(mtab->showMap ? 1 : 0);
    add(mtab->showMasks ? 1 : 0);
    if (mtab->mrsView.loaded) {
      const auto& mv = mtab->mrsView;
      add(mv.selectedVoxel);
      add(mv.overlayVoxels ? 1 : 0);
      add(mv.selectedTe);
      add(mv.pairTeMode ? 1 : 0);
      add(mv.normMode);
      add(mv.showSpec ? 1 : 0);
      add(mv.showFit ? 1 : 0);
      add(mv.showBaseline ? 1 : 0);
      add(mv.showResidual ? 1 : 0);
      add(mv.showPeakLabels ? 1 : 0);
      add(static_cast<long long>(mv.ppmMin * 1000.0));
      add(static_cast<long long>(mv.ppmMax * 1000.0));
      add(mv.scrollY);
      add(mv.hoverX);
      add(mv.hoverY);
      s += mv.copiedToast; s += L'|';
    }
    if (mtab->fmriView.loaded) {
      const auto& fv = mtab->fmriView;
      add(fv.active);
      add(fv.multi ? 1 : 0);
      for (char on : fv.multiOn) add(on ? 1 : 0);
      add(static_cast<int>(fv.atlasMode));
      add(static_cast<int>(fv.atlasStyle));
      add(static_cast<long long>(fv.atlasOpacity * 100.0));
      add(fv.showCoords ? 1 : 0);
      add(fv.showWarnings ? 1 : 0);
      add(fv.clusterScroll);
      add(fv.scrollY);
      add(fv.selectedCluster);
      add(fv.overlayRevision);
      add(fv.showAdvanced ? 1 : 0);
      add(fv.dragSlider);
      add(fv.copiedUntil != 0 && GetTickCount64() < fv.copiedUntil ? 1 : 0);
      add(fv.hoverValid ? 1 : 0);
      add(fv.hoverX);
      add(fv.hoverY);
      for (int q = 0; q < 3; ++q) add(static_cast<long long>(std::llround(fv.hoverLps[q] * 100.0)));
      add(fv.probe.valid ? 1 : 0);
      add(fv.probe.aalId);
      add(fv.probe.baId);
      for (int q = 0; q < 3; ++q) add(fv.probe.ijk[q]);
      add(static_cast<long long>(fv.thr.pUnc * 1e6));
      add(static_cast<long long>(fv.thr.tThr * 100.0));
      add(static_cast<long long>(fv.thr.zThr * 100.0));
      add(static_cast<long long>(fv.thr.pctMax * 10.0));
      add(fv.thr.cluster);
      add(fv.thr.keepNClusters);
      s += widen(fv.thr.hemi); s += L'|';
      s += fv.statusLine; s += L'|';
    }
    if (mtab->dynPetView.loaded) {
      const auto& dv = mtab->dynPetView;
      add(mtab->activeMapIndex);
      add(dv.selectedCluster);
      add(dv.compareAll ? 1 : 0);
      add(dv.chartMode);
      add(dv.showPeakCurve ? 1 : 0);
      add(dv.showSlopeFit ? 1 : 0);
      add(dv.showBgCurve ? 1 : 0);
      add(dv.voxelMode ? 1 : 0);
      add(dv.showThresholds ? 1 : 0);
      add(dv.recomputeGen);
      add(dv.showClassMask[0] ? 1 : 0);
      add(dv.showClassMask[1] ? 1 : 0);
      add(dv.showClassMask[2] ? 1 : 0);
      add(static_cast<long long>(dv.thr.tbrThreshold * 100.0));
      add(static_cast<long long>(dv.thr.sulThreshold * 100.0));
      add(static_cast<long long>(dv.thr.deltaTbr * 100.0));
      add(dv.thr.minClusterSize);
      add(static_cast<long long>(dv.thr.sigTimeFrom * 10.0));
      add(dv.thr.maskMetric);
      add(dv.thr.curveMetric);
      add(dv.cursorVoxel.valid ? 1 : 0);
      add(dv.cursorVoxel.ijk[0]);
      add(dv.cursorVoxel.ijk[1]);
      add(dv.cursorVoxel.ijk[2]);
      add(mtab->showMap ? 1 : 0);
      add(mtab->showMasks ? 1 : 0);
      add(dv.scrollY);
      add(dv.hoverX);
      add(dv.hoverY);
      s += dv.copiedToast; s += L'|';
    }
  }
  s += widen(g_state.series.description);
  s += widen(g_state.series.patientName); s += widen(g_state.series.patientId);
  s += widen(g_state.series.patientBirthDate); s += widen(g_state.series.studyDate);
  return s;
}

// Общие параметры кадра: изменились — пересчитать все панели. Локальные
// (индекс среза, режим) сюда не входят: их перерисовываем поштучно.
std::wstring sharedSignature(int width, int height) {
  std::wstring s;
  auto add = [&](long long v) { s += std::to_wstring(v); s += L'|'; };
  add(width); add(height);
  add(g_layoutRows); add(g_layoutCols);
  add(g_seriesPanel.visible ? 1 : 0);
  add(g_state.panX * 1000.0); add(g_state.panY * 1000.0);
  add(g_state.imageZoom * 1000.0);
  add(g_state.windowWidth); add(g_state.windowLevel);
  add(g_state.fusionLoaded ? 1 : 0); add(g_state.fusionVisible ? 1 : 0);
  add(g_state.suvMode); add(g_state.suv.available ? 1 : 0); add(g_state.suvLbm.available ? 1 : 0);
  add(g_state.histogramVisible ? 1 : 0);
  add(g_state.windowAuto ? 1 : 0);
  add(static_cast<long long>(g_state.mipYaw * 10)); add(static_cast<long long>(g_state.mipPitch * 10));
  add(static_cast<long long>(g_state.mipSlabMm * 10));
  add(static_cast<long long>(g_state.mipSlabOffsetMm * 10));
  add(static_cast<long long>(g_state.mipZoom * 100));
  add(static_cast<long long>(g_state.vrOpacity * 100));
  add(g_state.series.slices.size()); add(g_state.sliceCount);
  add(g_state.volumeWidth); add(g_state.volumeHeight); add(g_state.volumeDepth);
  s += widen(g_state.series.seriesInstanceUid);
  return s;
}

// --- Всплывающий выбор раскладки (в духе RadiAnt) --------------------------
constexpr int kLayoutCell = 30;
constexpr int kLayoutGap = 3;
constexpr int kLayoutPad = 7;

void layoutPopupGeometry(int width) {
  const RECT& button = g_panelButtons[kActionLayout].rect;
  const int cells = 3 * kLayoutCell + 2 * kLayoutGap;
  const int boxWidth = cells + 2 * kLayoutPad;
  const int boxHeight = cells + 2 * kLayoutPad + 22;
  int left = button.left - 6;
  left = std::clamp(left, 2, std::max(2, width - boxWidth - 2));
  const int top = contentTopY() + 5;
  g_layoutPopup.bounds = RECT{left, top, left + boxWidth, top + boxHeight};
  for (int row = 0; row < 3; ++row) {
    for (int col = 0; col < 3; ++col) {
      const int x = left + kLayoutPad + col * (kLayoutCell + kLayoutGap);
      const int y = top + kLayoutPad + row * (kLayoutCell + kLayoutGap);
      g_layoutPopup.cells[row * 3 + col] = RECT{x, y, x + kLayoutCell, y + kLayoutCell};
    }
  }
}

void toggleLayoutPopup() {
  RECT client{};
  GetClientRect(g_state.window, &client);
  layoutPopupGeometry(client.right - client.left);
  g_layoutPopup.visible = !g_layoutPopup.visible;
  g_layoutPopup.hover = -1;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

bool layoutPopupHit(int x, int y, int& rows, int& cols) {
  rows = cols = 0;
  if (!g_layoutPopup.visible) return false;
  POINT point{x, y};
  if (PtInRect(&g_layoutPopup.bounds, point) == FALSE) return false;
  for (int row = 0; row < 3; ++row) {
    for (int col = 0; col < 3; ++col) {
      if (PtInRect(&g_layoutPopup.cells[row * 3 + col], point) != FALSE) {
        rows = row + 1;
        cols = col + 1;
        return true;
      }
    }
  }
  return true;
}

void drawLayoutPopup(HDC dc, int width) {
  if (!g_layoutPopup.visible) return;
  layoutPopupGeometry(width);
  const RECT& box = g_layoutPopup.bounds;
  ui_tokens::drawRoundedBox(dc, box, 8, ui_tokens::kSurfaceElevated,
                            ui_tokens::kBorderHairline, 1);
  const int hoverRow = g_layoutPopup.hover >= 0 ? g_layoutPopup.hover / 3 : -1;
  const int hoverCol = g_layoutPopup.hover >= 0 ? g_layoutPopup.hover % 3 : -1;
  for (int row = 0; row < 3; ++row) {
    for (int col = 0; col < 3; ++col) {
      const RECT cell = g_layoutPopup.cells[row * 3 + col];
      const bool chosen = hoverRow >= 0 && hoverCol >= 0 && row <= hoverRow && col <= hoverCol;
      const bool current = row + 1 == g_layoutRows && col + 1 == g_layoutCols;
      const COLORREF cf = chosen ? ui_tokens::kAccentActiveFill
                                 : (current ? ui_tokens::kSurfaceHover : ui_tokens::kSurfacePill);
      const COLORREF cb = chosen ? ui_tokens::kAccent
                                 : (current ? ui_tokens::kBorderHover : ui_tokens::kBorderSubtle);
      ui_tokens::drawRoundedBox(dc, cell, 4, cf, cb, 1);
    }
  }
  const std::wstring caption = g_layoutPopup.hover >= 0
      ? std::to_wstring(g_layoutPopup.hover % 3 + 1) + L" x " +
            std::to_wstring(g_layoutPopup.hover / 3 + 1)
      : std::wstring(L"Сетка окон");
  SetTextColor(dc, RGB(198, 206, 218));
  RECT text{box.left, box.bottom - 22, box.right, box.bottom};
  DrawTextW(dc, caption.c_str(), -1, &text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

// --- 3D-курсор: крестик на всех плоскостях и синхронизация срезов ----------
bool imageToMm(double px, double py, double out[3]);

bool paneImageToMm(const PlaneView& view, double px, double py, double out[3]);

void placeCursor3d(int pane, int x, int y) {
  RECT client{};
  GetClientRect(g_state.window, &client);
  const int width = client.right - client.left;
  const int height = client.bottom - client.top;
  const PlaneView view = planeViewOf(pane, width, height);
  double px = 0, py = 0;
  if (!screenToImage(pane, static_cast<double>(x - view.area.left),
                     static_cast<double>(y - view.area.top), view.scale, px, py)) return;
  double mm[3] = {0, 0, 0};
  if (!paneImageToMm(view, px, py, mm)) return;
  for (int i = 0; i < 3; ++i) g_cursor3d.mm[i] = mm[i];
  g_cursor3d.visible = true;
  const PaneGeom clicked = geomForPane(pane);
  const pet::VolumeGrid clickedGrid = clicked.ok ? gridFromGeom(clicked) : ctGeometry();
  g_cursor3d.hasSpace = clicked.ok && clicked.series != nullptr;
  if (g_cursor3d.hasSpace) {
    g_cursor3d.grid = clickedGrid;
    g_cursor3d.series = *clicked.series;
  } else {
    g_cursor3d.grid = pet::VolumeGrid{};
    g_cursor3d.series = pet::DicomSeries{};
  }
  g_cursor3d.sourcePane = pane;
  // Все панели встают на срез, соответствующий точке в мм пациента,
  // в своей сетке, а не в индексах серии, по которой кликнули.
  for (int i = 0; i < g_layout && i < kMaxPanes; ++i) {
    Pane& target = g_panes[i];
    if (i == pane) storePane(i);
    const PaneGeom geom = geomForPane(i);
    if (!geom.ok) continue;
    double point[3] = {mm[0], mm[1], mm[2]};
    // t72u: связанные окна корегистрации (в т.ч. разные исследования) — через
    // матрицу; только на вкладке «Коррегистрация» (coregPanesLinked).
    if (i != pane && coregPanesLinked(pane, i)) {
      mapMmThroughCoregLink(pane, i, point);
    } else if (clicked.ok && !samePatientSpace(clickedGrid, gridFromGeom(geom), *clicked.series,
                                               *geom.series)) {
      continue;
    }
    double voxel[3] = {0, 0, 0};
    gridCoords(gridFromGeom(geom), point, voxel);
    if (target.viewMode >= 1 && target.viewMode <= 3) {
      const MprAxes axes = mprAxes(*geom.series, target.viewMode);
      const int limit = std::max(axisSizeOf(axes.fixedAxis, geom) - 1, 0);
      target.mprIndex = std::clamp(static_cast<int>(std::llround(voxel[axes.fixedAxis])), 0, limit);
    } else if (target.viewMode == 0) {
      target.sliceIndex = (geom.series && !geom.series->slices.empty())
                              ? pet::closestSliceIndexByPositionMm(*geom.series, point)
                              : std::clamp(static_cast<int>(std::llround(voxel[2])), 0,
                                           std::max(geom.depth - 1, 0));
    }
    g_paneDirty[i] = true;
  }
  // render() в начале кадра записывает g_state обратно в активное окно.
  // Если индексы курсора остались только в g_panes, этот store откатывал
  // активное окно, а синхронизация потом уводила соседние.
  if (g_activePane >= 0 && g_activePane < kMaxPanes) {
    g_state.sliceIndex = g_panes[g_activePane].sliceIndex;
    g_state.mprIndex = g_panes[g_activePane].mprIndex;
  }
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
  mpr3d::followPatient(g_cursor3d.mm);
}

void drawCursor3d(HDC dc, int width, int height) {
  if (!g_cursor3d.visible) return;
  for (int pane = 0; pane < g_layout; ++pane) {
    const PaneGeom geom = geomForPane(pane);
    if (!geom.ok || geom.series == nullptr) continue;
    const pet::VolumeGrid grid = gridFromGeom(geom);
    // Курсор чужого исследования/пространства не рисуем: иначе после открытия
    // другой серии в соседнем окне крест уезжал в него или за край панели.
    double cursorMm[3] = {g_cursor3d.mm[0], g_cursor3d.mm[1], g_cursor3d.mm[2]};
    const int srcPane = g_cursor3d.sourcePane;
    if (srcPane >= 0 && srcPane != pane && coregPanesLinked(srcPane, pane)) {
      // t72u: перенос точки курсора в систему этого окна через корегистрацию.
      mapMmThroughCoregLink(srcPane, pane, cursorMm);
    } else if (g_cursor3d.hasSpace &&
               !samePatientSpace(g_cursor3d.grid, grid, g_cursor3d.series, *geom.series)) {
      continue;
    }
    double voxel[3] = {0, 0, 0};
    gridCoords(grid, cursorMm, voxel);
    bool inBounds = true;
    for (int axis = 0; axis < 3; ++axis) {
      const int n = std::max(axisSizeOf(axis, geom), 1);
      if (voxel[axis] < -0.5 || voxel[axis] > static_cast<double>(n) - 0.5) inBounds = false;
    }
    if (!inBounds) continue;
    const PlaneView view = planeViewOf(pane, width, height);
    const MprAxes axes = view.viewMode == 0 ? MprAxes{2, CartAxis{0, 1}, CartAxis{1, 1}, false}
                                           : mprAxes(*geom.series, view.viewMode);
    const int outWidth = std::max(axisSizeOf(axes.u.axis, geom), 1);
    const int outHeight = std::max(axisSizeOf(axes.v.axis, geom), 1);
    double px = 0, py = 0, fixed = 0;
    if (view.viewMode == 0) {
      px = voxel[0];
      py = voxel[1];
      fixed = voxel[2];
    } else if (view.viewMode >= 1 && view.viewMode <= 3) {
      px = axes.u.sign < 0 ? outWidth - 1 - voxel[axes.u.axis] : voxel[axes.u.axis];
      py = axes.vFlip ? outHeight - 1 - voxel[axes.v.axis] : voxel[axes.v.axis];
      fixed = voxel[axes.fixedAxis];
    } else {
      continue;
    }
    const bool onSlice =
        std::fabs(fixed - view.index) <= 1.0 ||
        (view.viewMode == 0 && geom.series && !geom.series->slices.empty() &&
         std::abs(pet::closestSliceIndexByPositionMm(*geom.series, cursorMm) - view.index) <= 1);
    if (!onSlice) continue;
    double sx = 0, sy = 0;
    if (!planePixelToScreen(view.area, view.scale, px, py, sx, sy)) continue;
    const int cx = static_cast<int>(view.area.left + sx);
    const int cy = static_cast<int>(view.area.top + sy);
    // Тонкий крест: короткие лучи (24 пикселя) с тёмной подложкой в один
    // пиксель, чтобы читался и на ярком ПЭТ. Раньше это был прицел-кольцо с
    // точкой — он занимал много места и закрывал анатомию.
    constexpr int arm = 12;
    HPEN shadow = CreatePen(PS_SOLID, 1, RGB(8, 12, 16));
    HGDIOBJ previous = SelectObject(dc, shadow);
    MoveToEx(dc, cx - arm + 1, cy + 1, nullptr);
    LineTo(dc, cx + arm + 2, cy + 1);
    MoveToEx(dc, cx + 1, cy - arm + 1, nullptr);
    LineTo(dc, cx + 1, cy + arm + 2);
    SelectObject(dc, previous);
    DeleteObject(shadow);
    HPEN cross = CreatePen(PS_SOLID, 1, RGB(80, 230, 200));
    previous = SelectObject(dc, cross);
    MoveToEx(dc, cx - arm, cy, nullptr);
    LineTo(dc, cx + arm + 1, cy);
    MoveToEx(dc, cx, cy - arm, nullptr);
    LineTo(dc, cx, cy + arm + 1);
    SelectObject(dc, previous);
    DeleteObject(cross);
  }
}

wchar_t orientationLetter(double x, double y, double z) {
  const double ax = std::fabs(x);
  const double ay = std::fabs(y);
  const double az = std::fabs(z);
  // DICOM LPS: +X Left, +Y Posterior, +Z Superior.
  if (ax >= ay && ax >= az) return x >= 0.0 ? L'L' : L'R';
  if (ay >= ax && ay >= az) return y >= 0.0 ? L'P' : L'A';
  return z >= 0.0 ? L'S' : L'I';
}

void drawOrientationLabels(HDC dc, int width, int height) {
  SetBkMode(dc, TRANSPARENT);
  SetTextColor(dc, RGB(220, 230, 245));
  HFONT font = CreateFontW(16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
  HGDIOBJ oldFont = font ? SelectObject(dc, font) : nullptr;
  for (int pane = 0; pane < g_layout; ++pane) {
    if (g_panes[pane].layer == 2) continue;
    const PaneGeom geom = geomForPane(pane);
    if (!geom.ok || geom.series == nullptr) continue;
    const pet::DicomSeries& series = *geom.series;
    const int viewMode = g_panes[pane].viewMode;
    double row[3] = {series.rowDirection[0], series.rowDirection[1], series.rowDirection[2]};
    double col[3] = {series.columnDirection[0], series.columnDirection[1],
                     series.columnDirection[2]};
    if (viewMode >= 1 && viewMode <= 3) {
      const MprAxes axes = mprAxes(series, viewMode);
      const double* dirs[3] = {series.rowDirection, series.columnDirection,
                               series.normalDirection};
      for (int i = 0; i < 3; ++i) {
        row[i] = dirs[axes.u.axis][i] * static_cast<double>(axes.u.sign);
        col[i] = dirs[axes.v.axis][i] * static_cast<double>(axes.v.sign);
      }
      if (axes.vFlip) {
        for (int i = 0; i < 3; ++i) col[i] = -col[i];
      }
    } else if (viewMode != 0) {
      continue;
    }
    const RECT area = paneRect(pane, width, height);
    wchar_t left = orientationLetter(-row[0], -row[1], -row[2]);
    wchar_t right = orientationLetter(row[0], row[1], row[2]);
    wchar_t top = orientationLetter(-col[0], -col[1], -col[2]);
    wchar_t bottom = orientationLetter(col[0], col[1], col[2]);
    const int rq = g_panes[pane].rotQuarter & 3;
    if (rq == 1) {
      const wchar_t t = top; top = left; left = bottom; bottom = right; right = t;
    } else if (rq == 2) {
      std::swap(top, bottom);
      std::swap(left, right);
    } else if (rq == 3) {
      const wchar_t t = top; top = right; right = bottom; bottom = left; left = t;
    }
    if (g_panes[pane].flipH) std::swap(left, right);
    if (g_panes[pane].flipV) std::swap(top, bottom);
    wchar_t buf[2] = {};
    SIZE size{};
    buf[0] = left;
    GetTextExtentPoint32W(dc, buf, 1, &size);
    TextOutW(dc, area.left + 6, (area.top + area.bottom - size.cy) / 2, buf, 1);
    buf[0] = right;
    GetTextExtentPoint32W(dc, buf, 1, &size);
    TextOutW(dc, area.right - size.cx - 6, (area.top + area.bottom - size.cy) / 2, buf, 1);
    buf[0] = top;
    GetTextExtentPoint32W(dc, buf, 1, &size);
    TextOutW(dc, (area.left + area.right - size.cx) / 2, area.top + 6, buf, 1);
    buf[0] = bottom;
    GetTextExtentPoint32W(dc, buf, 1, &size);
    TextOutW(dc, (area.left + area.right - size.cx) / 2, area.bottom - size.cy - 6, buf, 1);
  }
  if (oldFont) SelectObject(dc, oldFont);
  if (font) DeleteObject(font);
}


// Класс плоскости панели для линий пересечения:
// 0 — аксиальная (нормаль ≈ H-F), 1 — корональная (≈ A-P), 2 — сагиттальная (≈ L-R).
// viewMode 1/2/3 — выбранный MPR; viewMode 0 — родная плоскость серии по доминирующей
// оси нормали в LPS. Серии «чуть под углом», но обе аксиальные, считаются одной плоскостью.
int panePlaneClass(int pane) {
  if (pane < 0 || pane >= kMaxPanes) return -1;
  const int viewMode = g_panes[pane].viewMode;
  if (viewMode == 1) return 0;  // axial
  if (viewMode == 2) return 1;  // coronal
  if (viewMode == 3) return 2;  // sagittal
  if (viewMode != 0) return -1;
  const PaneGeom geom = geomForPane(pane);
  if (!geom.ok || geom.series == nullptr) return -1;
  const pet::DicomSeries& series = *geom.series;
  double n[3] = {series.normalDirection[0], series.normalDirection[1], series.normalDirection[2]};
  if (!series.hasOrientation) {
    // Без ориентации считаем стек аксиальным — как обычно в DICOM.
    return 0;
  }
  const double ax = std::fabs(n[0]);
  const double ay = std::fabs(n[1]);
  const double az = std::fabs(n[2]);
  if (az >= ax && az >= ay) return 0;  // normal ~ Superior/Inferior → axial
  if (ay >= ax && ay >= az) return 1;  // normal ~ Anterior/Posterior → coronal
  return 2;                            // normal ~ Left/Right → sagittal
}

void drawReferenceLines(HDC dc, int width, int height) {
  if (g_layout < 2) return;
  HPEN pens[3] = {
      CreatePen(PS_SOLID, 1, RGB(255, 92, 92)),
      CreatePen(PS_SOLID, 1, RGB(92, 220, 120)),
      CreatePen(PS_SOLID, 1, RGB(92, 170, 255)),
  };
  for (int pane = 0; pane < g_layout; ++pane) {
    // 1.1.9: линии пересечений не рисуем в активном окне, где пользователь листает срезы.
    if (pane == g_activePane) continue;
    if (g_panes[pane].layer == 2) continue;
    const PaneGeom geom = geomForPane(pane);
    if (!geom.ok || geom.series == nullptr) continue;
    const pet::VolumeGrid grid = gridFromGeom(geom);
    if (grid.width <= 0 || grid.height <= 0 || grid.depth <= 0) continue;
    const PlaneView view = planeViewOf(pane, width, height);
    if (view.viewMode < 0 || view.viewMode > 3) continue;
    const MprAxes curAxes =
        view.viewMode == 0 ? MprAxes{2, {0, 1}, {1, 1}, false}
                           : mprAxes(*geom.series, view.viewMode);
    const int planeW = view.viewMode == 0
                           ? std::max(geom.width, 1)
                           : std::max(axisSizeOf(curAxes.u.axis, geom), 1);
    const int planeH = view.viewMode == 0
                           ? std::max(geom.height, 1)
                           : std::max(axisSizeOf(curAxes.v.axis, geom), 1);

    auto planePixelToVoxel = [&](double px, double py, double out[3]) {
      if (view.viewMode == 0) {
        out[0] = px;
        out[1] = py;
        out[2] = static_cast<double>(view.index);
        return;
      }
      out[curAxes.fixedAxis] = static_cast<double>(view.index);
      out[curAxes.u.axis] =
          curAxes.u.sign < 0 ? static_cast<double>(planeW - 1) - px : px;
      out[curAxes.v.axis] =
          curAxes.vFlip ? static_cast<double>(planeH - 1) - py : py;
    };

    const int saved = SaveDC(dc);
    IntersectClipRect(dc, view.area.left, view.area.top, view.area.right, view.area.bottom);
    for (int other = 0; other < g_layout; ++other) {
      if (other == pane || g_panes[other].layer == 2) continue;
      const PaneGeom otherGeom = geomForPane(other);
      if (!otherGeom.ok || otherGeom.series == nullptr) continue;
      const pet::VolumeGrid otherGrid = gridFromGeom(otherGeom);
      if (!samePatientSpace(grid, otherGrid, *geom.series, *otherGeom.series)) continue;
      const int otherMode = g_panes[other].viewMode;
      if (otherMode < 0 || otherMode > 3) continue;
      // Одинаковая заявленная плоскость (обе аксиальные и т.п.) — линия не нужна,
      // даже если нормали чуть расходятся и плоскости не строго параллельны.
      const int curClass = panePlaneClass(pane);
      const int otherClass = panePlaneClass(other);
      if (curClass >= 0 && curClass == otherClass) continue;
      const MprAxes otherAxes =
          otherMode == 0 ? MprAxes{2, {0, 1}, {1, 1}, false}
                         : mprAxes(*otherGeom.series, otherMode);
      const int otherIndex =
          otherMode == 0 ? g_panes[other].sliceIndex : g_panes[other].mprIndex;

      // Плоскость другого окна в мм LPS (точка + нормаль), а не индекс среза
      // как воксель чужого объёма — иначе линия уезжает на край кадра.
      double otherVoxel[3] = {0, 0, 0};
      const int otherUW =
          otherMode == 0 ? std::max(otherGeom.width, 1)
                         : std::max(axisSizeOf(otherAxes.u.axis, otherGeom), 1);
      const int otherVH =
          otherMode == 0 ? std::max(otherGeom.height, 1)
                         : std::max(axisSizeOf(otherAxes.v.axis, otherGeom), 1);
      otherVoxel[otherAxes.u.axis] = otherUW * 0.5;
      otherVoxel[otherAxes.v.axis] = otherVH * 0.5;
      otherVoxel[otherAxes.fixedAxis] = static_cast<double>(otherIndex);
      double planePointMm[3] = {0, 0, 0};
      gridPointMm(otherGrid, otherVoxel, planePointMm);
      const double* otherDirs[3] = {otherGrid.rowDirection, otherGrid.columnDirection,
                                    otherGrid.normalDirection};
      double planeNormalMm[3] = {otherDirs[otherAxes.fixedAxis][0],
                                 otherDirs[otherAxes.fixedAxis][1],
                                 otherDirs[otherAxes.fixedAxis][2]};

      double v00[3], v10[3], v01[3], mm00[3], mm10[3], mm01[3];
      planePixelToVoxel(0.0, 0.0, v00);
      planePixelToVoxel(1.0, 0.0, v10);
      planePixelToVoxel(0.0, 1.0, v01);
      gridPointMm(grid, v00, mm00);
      gridPointMm(grid, v10, mm10);
      gridPointMm(grid, v01, mm01);
      const double dPx = planeNormalMm[0] * (mm10[0] - mm00[0]) +
                         planeNormalMm[1] * (mm10[1] - mm00[1]) +
                         planeNormalMm[2] * (mm10[2] - mm00[2]);
      const double dPy = planeNormalMm[0] * (mm01[0] - mm00[0]) +
                         planeNormalMm[1] * (mm01[1] - mm00[1]) +
                         planeNormalMm[2] * (mm01[2] - mm00[2]);
      const double c0 = planeNormalMm[0] * (mm00[0] - planePointMm[0]) +
                        planeNormalMm[1] * (mm00[1] - planePointMm[1]) +
                        planeNormalMm[2] * (mm00[2] - planePointMm[2]);
      if (std::fabs(dPx) < 1e-9 && std::fabs(dPy) < 1e-9) continue;

      // A*px + B*py + C = 0 — сечение плоскости другого окна с текущим кадром.
      const double A = dPx;
      const double B = dPy;
      const double C = c0;
      double pts[4][2];
      int nPts = 0;
      auto addPoint = [&](double px, double py) {
        if (px < -0.5 || py < -0.5 || px > planeW - 0.5 || py > planeH - 0.5) return;
        for (int i = 0; i < nPts; ++i) {
          if (std::fabs(pts[i][0] - px) < 0.25 && std::fabs(pts[i][1] - py) < 0.25) return;
        }
        if (nPts < 4) {
          pts[nPts][0] = px;
          pts[nPts][1] = py;
          ++nPts;
        }
      };
      if (std::fabs(B) > 1e-9) {
        addPoint(0.0, -C / B);
        addPoint(static_cast<double>(planeW - 1), -(A * (planeW - 1) + C) / B);
      }
      if (std::fabs(A) > 1e-9) {
        addPoint(-C / A, 0.0);
        addPoint(-(B * (planeH - 1) + C) / A, static_cast<double>(planeH - 1));
      }
      if (nPts < 2) continue;

      double sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
      if (!planePixelToScreen(view.area, view.scale, pts[0][0], pts[0][1], sx0, sy0) ||
          !planePixelToScreen(view.area, view.scale, pts[1][0], pts[1][1], sx1, sy1)) {
        continue;
      }
      HGDIOBJ old = SelectObject(dc, pens[other % 3]);
      MoveToEx(dc, static_cast<int>(view.area.left + sx0),
               static_cast<int>(view.area.top + sy0), nullptr);
      LineTo(dc, static_cast<int>(view.area.left + sx1),
             static_cast<int>(view.area.top + sy1));
      SelectObject(dc, old);
    }
    RestoreDC(dc, saved);
  }
  for (HPEN pen : pens) DeleteObject(pen);
}

void drawPaneCloseButtons(HDC dc, int width, int height) {
  for (RECT& rect : g_paneCloseRects) rect = RECT{0, 0, 0, 0};
  SetBkMode(dc, TRANSPARENT);
  for (int pane = 0; pane < g_layout && pane < kMaxPanes; ++pane) {
    const RECT area = paneRect(pane, width, height);
    const RECT close{area.right - 28, area.top + 6, area.right - 8, area.top + 26};
    g_paneCloseRects[pane] = close;
    ui_tokens::drawRoundedBox(dc, close, 5, ui_tokens::kSurfaceHudPill,
                              ui_tokens::kBorderSubtle, 1);
    SetTextColor(dc, ui_tokens::kTextSecondary);
    RECT tr = close;
    DrawTextW(dc, L"×", -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  }
}


bool annotationVisibleOnPlane(const Annotation& annotation, const PlaneView& view);
// Экранные координаты 2D-измерения относительно панели (см. реализацию ниже).
void annotationPaneRect(const Annotation& annotation, const PlaneView& view, double& x0, double& y0,
                        double& x1, double& y1);

RECT g_thresholdModeRects[3] = {};

// Вертикальная шкала окна ПЭТ на кадре: сверху и снизу значения, посередине
// градиент карты. Средняя кнопка мыши на шкале двигает окно — привычный
// радиологический жест вместо запоминания клавиш [ ] Shift Ctrl.
struct FusionScale {
  RECT rect{0, 0, 0, 0};
  int pane = -1;
};
FusionScale g_fusionScales[kMaxPanes];
struct FusionScaleDrag {
  bool active = false;
  int pane = -1;
  int startY = 0;
  double low = 0.0;
  double high = 0.0;
  // Значения шкалы на начало протяжки: тянем окно в единицах значений, а
  // процентили пересчитываем — так шаг ровный по всей шкале.
  double lowValue = 0.0;
  double highValue = 0.0;
  double spanValue = 0.0;
  bool widen = false;
};
FusionScaleDrag g_fusionScaleDrag;

// Захват мыши для протяжки по шкале окна ПЭТ отпускается не из обработчика
// WM_MBUTTONUP: под Wine ReleaseCapture оттуда роняет размотку исключения
// (падение в _Unwind_Resume после WM_CAPTURECHANGED). Флаг отпускается сразу
// после возврата в цикл сообщений.
bool g_pendingCaptureRelease = false;

void flushPendingCaptureRelease(HWND window) {
  if (!g_pendingCaptureRelease) return;
  g_pendingCaptureRelease = false;
  if (GetCapture() == window) ReleaseCapture();
}

// Значения окна ПЭТ в единицах, в которых подписаны измерения.
double fusionScaleValue(double raw) {
  const pet::SuvCalibration& shown = displaySuv();
  if (suvShown() && shown.factor > 0.0) return raw * shown.factor;
  return raw;
}

void drawThresholdModeBar(HDC dc, int width, int height) {
  for (RECT& rect : g_thresholdModeRects) rect = RECT{0, 0, 0, 0};
  // Полоса режима нужна не только пороговому VOI: SUVbw/SUVlbm — это шкала
  // всех измерений. Показываем её, когда есть ПЭТ и хоть одно измерение с
  // ПЭТ-статистикой — и только в окне, связанном с ПЭТ (фьюжн, ПЭТ-слой или
  // сама ПЭТ-серия): в окне с одной МРТ эти кнопки не активны.
  if (!paneShowsPet(g_activePane)) return;
  const bool petReady = g_state.fusionLoaded || g_state.suv.available || g_state.suvLbm.available;
  if (!petReady) return;
  bool haveMeasurement = anyThresholdValid();
  for (const Annotation& item : g_annotations) {
    if (item.statsKind == 1 && item.pane == g_activePane) haveMeasurement = true;
  }
  if (!haveMeasurement) return;
  const RECT pane = paneRect(g_activePane, width, height);
  if (pane.bottom - pane.top < 48 || pane.right - pane.left < 160) return;
  const wchar_t* labels[3] = {L"%", L"SUVbw", L"SUVlbm"};
  int x = pane.left + 8;
  const int y = pane.bottom - 30;
  for (int i = 0; i < 3; ++i) {
    if (i != 0 && !(g_threshold.valid ? g_threshold.usePet : petReady)) continue;
    const bool enabled = i == 0 ? g_threshold.valid
                                : (i == 1 ? g_state.suv.available : g_state.suvLbm.available);
    const int chip = i == 0 ? 36 : 74;
    if (x + chip > pane.right - 8) break;
    RECT rect{x, y, x + chip, y + 22};
    g_thresholdModeRects[i] = rect;
    const bool on = (i == 0 ? (g_threshold.valid && g_threshold.mode == 0)
                            : g_state.suvMode == i) && enabled;
    HBRUSH brush = CreateSolidBrush(!enabled ? RGB(28, 32, 38)
                                             : (on ? RGB(52, 116, 214) : RGB(36, 44, 58)));
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
    SetTextColor(dc, enabled ? RGB(240, 244, 250) : RGB(110, 118, 130));
    DrawTextW(dc, labels[i], -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    x = rect.right + 4;
  }
  if (g_threshold.usePet && g_state.suvPeak > 0.0 && x + 90 < pane.right) {
    const std::wstring peak = L"SUVpeak " + fmtNumber(g_state.suvPeak, 2);
    SetTextColor(dc, RGB(255, 214, 120));
    TextOutW(dc, x + 4, y + 3, peak.c_str(), static_cast<int>(peak.size()));
  }
}

bool thresholdLabelClick(int x, int y) {
  if (!g_threshold.valid) return false;
  if (g_thresholdLabelRect.right <= g_thresholdLabelRect.left) return false;
  POINT point{x, y};
  if (PtInRect(&g_thresholdLabelRect, point) == FALSE) return false;
  // Ctrl+клик по подписи — указать воксель с максимумом (3D-курсор + срез).
  if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
    jumpThresholdToMax();
    return true;
  }
  cycleSuvMode();
  if (g_threshold.mode != 0) g_threshold.mode = 0;
  adjustThreshold(0);
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
  return true;
}

bool thresholdModeClick(int x, int y) {
  POINT point{x, y};
  for (int i = 0; i < 3; ++i) {
    if (g_thresholdModeRects[i].right <= g_thresholdModeRects[i].left) continue;
    if (PtInRect(&g_thresholdModeRects[i], point) == FALSE) continue;
    if (i == 0) {
      if (!g_threshold.valid) continue;
      setThresholdMode(0);
      return true;
    }
    const int targetMode = i == 1 ? kSuvBw : kSuvLbm;
    const pet::SuvCalibration& cal = targetMode == kSuvLbm ? g_state.suvLbm : g_state.suv;
    if (!cal.available) {
      showWarning(g_state.window,
                  cal.note.empty() ? "SUV недоступен для этой ПЭТ-серии" : cal.note,
                  L"Aegleum: SUV");
      return true;
    }
    setSuvMode(targetMode);
    return true;
  }
  return false;
}

// Шкала окна ПЭТ: градиент выбранной карты, сверху и снизу значения окна.
// Тянуть её средней кнопкой — это и есть регулировка окна фьюжна.
void drawFusionScales(HDC dc, int width, int height) {
  for (FusionScale& scale : g_fusionScales) scale = FusionScale{};
  static HBRUSH g_gradientBrushes[3][256] = {};
  static bool g_gradientInit[3] = {false, false, false};
  auto brushesFor = [&](pet::ColourMap map) -> HBRUSH* {
    const int idx = std::clamp(static_cast<int>(map), 0, 2);
    if (!g_gradientInit[idx]) {
      std::vector<std::uint8_t> ramp(256);
      for (int i = 0; i < 256; ++i) ramp[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(i);
      std::vector<std::uint8_t> lut;
      pet::applyColourMap(ramp.data(), ramp.size(), static_cast<pet::ColourMap>(idx), lut);
      for (int i = 0; i < 256; ++i) {
        const std::size_t at = static_cast<std::size_t>(i) * 3;
        g_gradientBrushes[idx][i] = CreateSolidBrush(
            lut.empty() ? RGB(i, i, i) : RGB(lut[at], lut[at + 1], lut[at + 2]));
      }
      g_gradientInit[idx] = true;
    }
    return g_gradientBrushes[idx];
  };
  for (int pane = 0; pane < g_layout; ++pane) {
    const Pane& ps = g_panes[std::clamp(pane, 0, kMaxPanes - 1)];
    const int layer = ps.layer;
    if (layer == 0 || layer == 2) continue;
    const bool liveHere = (g_activeSeriesPane == pane) ||
                          (g_activeSeriesPane < 0 && pane == g_activePane);
    const bool fLoaded = liveHere ? g_state.fusionLoaded : g_paneFusion[pane].loaded;
    const bool fVisible = liveHere ? g_state.fusionVisible : g_paneFusion[pane].visible;
    if (!fLoaded || !fVisible) continue;
    const pet::VolumeGrid& fVol = liveHere ? g_state.fusionVolume : g_paneFusion[pane].volume;
    const pet::FusionParams& fPar = liveHere ? g_state.fusionParams : g_paneFusion[pane].params;
    const pet::FusionWindow window = pet::fusionWindowFor(fVol, fPar);
    if (!(window.high > window.low)) continue;
    const pet::ColourMap scaleMap =
        ps.map == pet::ColourMap::Gray ? pet::ColourMap::HotIron : ps.map;
    HBRUSH* g_gradientBrushes = brushesFor(scaleMap);
    const RECT area = paneRect(pane, width, height);
    if (area.right - area.left < 150 || area.bottom - area.top < 160) continue;
    const PaneGeom pgeom = geomForPane(pane);
    if (pgeom.series && pgeom.series->color) continue;
    const int barWidth = 14;
    const int barHeight = std::clamp(static_cast<int>(area.bottom - area.top) - 140, 90, 300);
    const int left = area.right - barWidth - 26;
    const int top = area.top + 74;
    RECT bar{left, top, left + barWidth, top + barHeight};
    // Градиент: снизу низ окна, сверху верх.
    for (int y = 0; y < barHeight; ++y) {
      const double norm = 1.0 - static_cast<double>(y) / std::max(barHeight - 1, 1);
      const int level = std::clamp(static_cast<int>(std::lround(norm * 255.0)), 0, 255);
      RECT line{bar.left, bar.top + y, bar.right, bar.top + y + 1};
      FillRect(dc, &line, g_gradientBrushes[level]);
    }
    HPEN border = CreatePen(PS_SOLID, 1, RGB(220, 226, 236));
    HGDIOBJ oldPen = SelectObject(dc, border);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, bar.left - 1, bar.top - 1, bar.right + 1, bar.bottom + 1);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(border);
    const double highValue = fusionScaleValue(window.high);
    const double lowValue = fusionScaleValue(window.low);
    const std::wstring highText = fmtNumber(highValue, suvShown() ? 2 : 0);
    const std::wstring lowText = fmtNumber(lowValue, suvShown() ? 2 : 0);
    SetTextColor(dc, RGB(240, 244, 250));
    SIZE extent{};
    GetTextExtentPoint32W(dc, highText.c_str(), static_cast<int>(highText.size()), &extent);
    TextOutW(dc, bar.left + (barWidth - extent.cx) / 2, bar.top - 17,
             highText.c_str(), static_cast<int>(highText.size()));
    GetTextExtentPoint32W(dc, lowText.c_str(), static_cast<int>(lowText.size()), &extent);
    TextOutW(dc, bar.left + (barWidth - extent.cx) / 2, bar.bottom + 3,
             lowText.c_str(), static_cast<int>(lowText.size()));
    // Зона захвата шире самой шкалы: попасть мышью в 14 пикселей неудобно.
    g_fusionScales[std::clamp(pane, 0, kMaxPanes - 1)].rect =
        RECT{bar.left - 8, bar.top - 22, bar.right + 8, bar.bottom + 20};
    g_fusionScales[std::clamp(pane, 0, kMaxPanes - 1)].pane = pane;
  }
}

bool fusionScaleHit(int x, int y, int& pane) {
  for (const FusionScale& scale : g_fusionScales) {
    if (scale.pane < 0 || scale.rect.right <= scale.rect.left) continue;
    const POINT point{x, y};
    if (PtInRect(&scale.rect, point) == FALSE) continue;
    pane = scale.pane;
    return true;
  }
  return false;
}

// Номер измерения: маленький квадрат с цифрой. Место под цифру дешевле, чем
// строка с «ср/макс/V», которая закрывала очаг.
void drawMeasurementBadge(HDC dc, int number, int x, int y, COLORREF colour) {
  if (number <= 0) return;
  const std::wstring label = std::to_wstring(number);
  SIZE extent{};
  GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &extent);
  const int boxWidth = std::max<int>(extent.cx + 10, 18);
  const int boxHeight = std::max<int>(extent.cy + 2, 16);
  RECT box{x, y, x + boxWidth, y + boxHeight};
  HBRUSH background = CreateSolidBrush(RGB(20, 26, 34));
  FillRect(dc, &box, background);
  DeleteObject(background);
  HBRUSH fill = CreateSolidBrush(RGB(255, 214, 64));
  HGDIOBJ oldBrush = SelectObject(dc, fill);
  HPEN pen = CreatePen(PS_SOLID, 1, colour);
  HGDIOBJ oldPen = SelectObject(dc, pen);
  RoundRect(dc, box.left, box.top, box.right, box.bottom, 6, 6);
  SelectObject(dc, oldPen);
  SelectObject(dc, oldBrush);
  DeleteObject(pen);
  DeleteObject(fill);
  SetTextColor(dc, RGB(20, 24, 30));
  RECT text = box;
  text.left += 5;
  DrawTextW(dc, label.c_str(), -1, &text, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  SetTextColor(dc, colour);
}

// Список измерений внизу панели: «номер: цифры». Так цифры не наезжают на
// анатомию и всегда читаются одним столбцом.
bool suvModeBarVisible() {
  const bool petReady = g_state.fusionLoaded || g_state.suv.available || g_state.suvLbm.available;
  if (!petReady) return false;
  bool haveMeasurement = anyThresholdValid();
  for (const Annotation& item : g_annotations) {
    if (item.statsKind == 1) haveMeasurement = true;
  }
  return haveMeasurement;
}

void drawMeasurementList(HDC dc, int width, int height) {
  for (int pane = 0; pane < g_layout; ++pane) {
    const RECT area = paneRect(pane, width, height);
    if (area.right - area.left < 120 || area.bottom - area.top < 90) continue;
    int bottom = area.bottom - 8;
    // Нижняя строка занята счётчиком среза (один кадр) и баром режима SUV.
    if (g_layout == 1) bottom -= 20;
    if (pane == g_activePane && suvModeBarVisible()) bottom -= 28;
    int y = bottom;
    for (int i = static_cast<int>(g_annotations.size()) - 1; i >= 0; --i) {
      const Annotation& a = g_annotations[static_cast<std::size_t>(i)];
      if (a.pane != pane || a.tool == kToolRuler || a.tool == kToolAngle ||
          a.tool == kToolArrow || a.tool == kToolPencil || a.text.empty()) continue;
      if (a.hasVolume) {
        // Цифры VOI относятся к срезу, на котором срез реально пересекает VOI.
        const PlaneView own = planeViewOf(a.pane, width, height);
        double px = 0, py = 0, rx = 0, ry = 0;
        bool shapeRect = false;
        if (!voiCrossSection(a, own, px, py, rx, ry, shapeRect)) continue;
      } else if (a.sliceMode >= 0) {
        const PlaneView own = planeViewOf(a.pane, width, height);
        if (own.viewMode != a.sliceMode || own.index != a.sliceIndex) continue;
      }
      const std::wstring line = std::to_wstring(i + 1) + L": " + a.text;
      // t74: строка подстраивается под ширину окна — длинная подпись
      // переносится на несколько строк (раньше просто обрезалась многоточием,
      // и при сужении окна цифры пропадали).
      const int rowWidth = std::max(40, static_cast<int>(area.right - area.left) - 16 - 8);
      RECT calc{0, 0, rowWidth, 0};
      DrawTextW(dc, line.c_str(), -1, &calc, DT_LEFT | DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
      int rowHeight = std::clamp(static_cast<int>(calc.bottom) + 2, 16, 80);
      bool clipped = false;
      if (y - rowHeight < area.top + 4) {
        rowHeight = 16;
        clipped = true;
        if (y - rowHeight < area.top + 4) break;
      }
      RECT row{area.left + 8, y - rowHeight, area.right - 8, y};
      HBRUSH background = CreateSolidBrush(RGB(16, 20, 26));
      FillRect(dc, &row, background);
      DeleteObject(background);
      if (a.selected) {
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
        HGDIOBJ oldPen = SelectObject(dc, pen);
        HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, row.left, row.top, row.right, row.bottom);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(pen);
      }
      SetTextColor(dc, a.selected ? RGB(255, 255, 255) : RGB(255, 214, 64));
      RECT text = row;
      text.left += 4;
      if (rowHeight <= 16) {
        DrawTextW(dc, line.c_str(), -1, &text,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
      } else {
        text.top += 1;
        text.bottom -= 1;
        DrawTextW(dc, line.c_str(), -1, &text,
                  DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX);
      }
      (void)clipped;
      y -= rowHeight + 2;
    }
  }
}


// ---- Тонкая полоса прокрутки срезов у правого края каждого окна ----------
// Клик или протяжка по ней переводит серию на дальний срез: не нужно долго
// крутить колесо или протаскивать весь стек мышью.
constexpr int kScrollbarWidth = 6;      // видимая ширина дорожки
constexpr int kScrollbarHitExtra = 5;   // на сколько пикселей мышью можно промахнуться
int g_scrollbarDragPane = -1;           // какую панель сейчас тянем (-1 — нет)
pet::WheelScrollState g_wheelScroll;
struct SliceDragState {
  bool valid = false;
  int startY = 0;
  int startIndex = 0;
  int lastIndex = 0;
  int pane = -1;
  int viewMode = 0;
  std::string seriesUid;
};
SliceDragState g_sliceDrag;
void syncSlicesFromActive();

int paneScrollMode(int pane) {
  return pane == g_activePane ? g_state.viewMode : g_panes[pane].viewMode;
}

int paneScrollIndex(int pane) {
  const int mode = paneScrollMode(pane);
  const bool mpr = mode >= 1 && mode <= 3;
  if (pane == g_activePane) return mpr ? g_state.mprIndex : g_state.sliceIndex;
  return mpr ? g_panes[pane].mprIndex : g_panes[pane].sliceIndex;
}

// Сколько срезов листает панель: исходный стек или выбранная плоскость MPR.
// У активной панели серия лежит в g_state, у остальных — в своём слоте.
int paneStackCount(int pane) {
  if (pane < 0 || pane >= kMaxPanes || pane >= g_layout) return 0;
  if (g_panes[pane].layer == 2) return 0;
  const int mode = paneScrollMode(pane);
  const bool mip = pane == g_activePane ? g_state.mipMode : g_panes[pane].mipMode;
  if (mip || mode < 0 || mode > 3) return 0;
  if (mode >= 1 && mode <= 3) {
    if (pane == g_activePane) {
      const int count = mprSliceCount();
      if (count > 0) return count;
    }
    const PaneGeom geom = geomForPane(pane);
    if (geom.series == nullptr) return 0;
    return axisSizeOf(mprAxes(*geom.series, mode).fixedAxis, geom);
  }
  if (pane == g_activePane) return g_state.sliceCount;
  if (g_paneSeries[pane].loaded) return g_paneSeries[pane].sliceCount;
  if (g_activeSeriesPane < 0) return g_state.sliceCount;   // серия общая для панелей
  return 0;
}

// Дорожка и бегунок полосы. false — полосы у этой панели нет.
bool paneScrollbarRects(int pane, int width, int height, RECT& track, RECT& thumb) {
  const int count = paneStackCount(pane);
  if (count <= 1) return false;
  int index = paneScrollIndex(pane);
  index = std::clamp(index, 0, count - 1);
  const RECT area = paneRect(pane, width, height);
  const int top = area.top + 6;
  const int bottom = area.bottom - 30;   // не закрываем нижние подписи окна
  const int trackHeight = bottom - top;
  if (trackHeight < 48) return false;
  const int right = area.right - 4;
  track = RECT{right - kScrollbarWidth, top, right, bottom};
  const int thumbHeight = std::clamp(trackHeight * 12 / std::max(count, 1), 18, trackHeight);
  const int span = trackHeight - thumbHeight;
  const int y = top + span * index / (count - 1);
  thumb = RECT{track.left, y, track.right, y + thumbHeight};
  return true;
}

void drawPaneScrollbars(HDC dc, int width, int height) {
  for (int pane = 0; pane < g_layout && pane < kMaxPanes; ++pane) {
    RECT track{}, thumb{};
    if (!paneScrollbarRects(pane, width, height, track, thumb)) continue;
    const bool active = pane == g_activePane;
    HGDIOBJ oldBrush = nullptr;
    HGDIOBJ oldPen = nullptr;
    HPEN none = static_cast<HPEN>(GetStockObject(NULL_PEN));
    HBRUSH trackBrush = CreateSolidBrush(RGB(26, 30, 38));
    oldBrush = SelectObject(dc, trackBrush);
    oldPen = SelectObject(dc, none);
    RoundRect(dc, track.left, track.top, track.right + 1, track.bottom + 1, 5, 5);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(trackBrush);
    HBRUSH thumbBrush = CreateSolidBrush(active ? RGB(150, 170, 205) : RGB(96, 106, 124));
    oldBrush = SelectObject(dc, thumbBrush);
    oldPen = SelectObject(dc, none);
    RoundRect(dc, thumb.left - 1, thumb.top, thumb.right + 2, thumb.bottom + 1, 6, 6);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(thumbBrush);
  }
}

bool paneScrollbarHit(int x, int y, int width, int height, int& outPane) {
  for (int pane = 0; pane < g_layout && pane < kMaxPanes; ++pane) {
    RECT track{}, thumb{};
    if (!paneScrollbarRects(pane, width, height, track, thumb)) continue;
    if (x >= track.left - kScrollbarHitExtra && x <= track.right + kScrollbarHitExtra &&
        y >= track.top - 4 && y <= track.bottom + 4) {
      outPane = pane;
      return true;
    }
  }
  return false;
}

// Перевести панель на срез, соответствующий положению мыши на дорожке.
void scrollPaneToY(int pane, int y, int width, int height) {
  RECT track{}, thumb{};
  if (!paneScrollbarRects(pane, width, height, track, thumb)) return;
  const int count = paneStackCount(pane);
  if (count <= 1) return;
  const double t = std::clamp(static_cast<double>(y - track.top) /
                                  static_cast<double>(std::max<LONG>(track.bottom - track.top, 1)),
                              0.0, 1.0);
  const int target = static_cast<int>(std::lround(t * (count - 1)));
  if (pane != g_activePane) activatePane(pane);
  if (g_state.viewMode >= 1 && g_state.viewMode <= 3) {
    const int mprCount = paneStackCount(g_activePane);
    if (mprCount <= 1) return;
    const int mprTarget = static_cast<int>(std::lround(t * (mprCount - 1)));
    if (mprTarget == g_state.mprIndex && !g_state.mprCenterPending) return;
    g_state.mprCenterPending = false;
    g_state.mprIndex = mprTarget;
    g_panes[g_activePane].mprIndex = mprTarget;
    g_paneDirty[g_activePane] = true;
    syncSlicesFromActive();
    g_state.sliceDirty = true;
    if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
    return;
  }
  if (target == g_state.sliceIndex) return;
  g_state.sliceIndex = target;
  g_panes[g_activePane].sliceIndex = target;
  syncSlicesFromActive();
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

// Кэш статичной «обвязки» оверлея (панель серий с превью, всплывающие панели,
// панели модулей): всё, что рисуется после drawMapThresholdChip. При листании
// срезов эти пиксели не меняются, поэтому вместо повторной GDI-отрисовки
// переносим из снимка только те пиксели, которые обвязка изменила.
std::vector<std::uint32_t> g_chromeBefore;
std::vector<std::uint32_t> g_chromeAfter;
std::vector<std::uint32_t> g_chromeMask;  // 1 — пиксель изменён обвязкой

std::size_t overlayPixelCount() {
  const int scale = g_state.overlayScale > 0 ? g_state.overlayScale : 1;
  return static_cast<std::size_t>(g_state.overlayWidth) * scale *
         static_cast<std::size_t>(g_state.overlayHeight) * scale;
}

void uploadOverlayTexture(int width, int height) {
#ifdef _WIN32
  g_state.context->UpdateSubresource(g_state.overlayTexture, 0, nullptr, g_state.overlayBits,
                                     static_cast<UINT>(width) * 4, 0);
#else
  const int overlayScale = g_uiScale > 0 ? g_uiScale : 1;
  glrender::upload(g_state.overlayTexture, width * overlayScale, height * overlayScale, GL_BGRA,
                   g_state.overlayBits, g_state.error);
#endif
}

void snapshotOverlay(std::vector<std::uint32_t>& out) {
  GdiFlush();
  const std::size_t count = overlayPixelCount();
  const auto* bits = static_cast<const std::uint32_t*>(g_state.overlayBits);
  out.assign(bits, bits + count);
}

struct ChromeSpan {
  std::size_t start = 0;
  std::size_t len = 0;
};
std::vector<ChromeSpan> g_chromeSpans;

void captureChromeMask() {
  const std::size_t count = overlayPixelCount();
  if (g_chromeBefore.size() != count || g_chromeAfter.size() != count) {
    g_chromeCacheValid = false;
    g_chromeSpans.clear();
    return;
  }
  g_chromeSpans.clear();
  std::size_t i = 0;
  while (i < count) {
    while (i < count && g_chromeBefore[i] == g_chromeAfter[i]) ++i;
    if (i >= count) break;
    const std::size_t s = i;
    while (i < count && g_chromeBefore[i] != g_chromeAfter[i]) ++i;
    g_chromeSpans.push_back(ChromeSpan{s, i - s});
  }
  g_chromeCacheValid = true;
}

void applyChromeMask() {
  GdiFlush();
  const std::size_t count = overlayPixelCount();
  if (!g_chromeCacheValid || g_chromeAfter.size() != count) return;
  auto* bits = static_cast<std::uint32_t*>(g_state.overlayBits);
  const std::uint32_t* src = g_chromeAfter.data();
  for (const ChromeSpan& sp : g_chromeSpans) {
    std::memcpy(bits + sp.start, src + sp.start, sp.len * sizeof(std::uint32_t));
  }
}

#include "aegleum_watermark_data.hpp"

// Пустое окно: исследование ещё не открыто (или не открылось). Вместо
// демо-фантома показываем чёрный кадр с полупрозрачным логотипом Aegleum.
bool emptyViewport() {
  return !g_state.synthetic && g_state.series.slices.empty() && g_state.volumeVoxels.empty();
}

void showEmptyViewport() {
  g_state.synthetic = false;
  g_state.memoryVolume = false;
  g_state.series = pet::DicomSeries{};
  g_state.volumeVoxels.clear();
  g_state.cache.clear();
  g_state.sliceCount = 0;
  g_state.sliceIndex = 0;
  g_state.sliceDirty = true;
  g_state.title.clear();
  g_allPanesDirty = true;
}

// Логотип ~150 логических пикселей по ширине, 15 % непрозрачности,
// по центру области кадров. Пишем прямо в BGRA-буфер оверлея (физические
// пиксели), альфа учитывается шейдером оверлея на Windows и Linux.
void drawEmptyWatermark(int width, int height) {
  if (!g_state.overlayBits || width <= 0 || height <= 0) return;
  const int scale = g_state.overlayScale > 0 ? g_state.overlayScale : 1;
  const int bufW = g_state.overlayWidth * scale;
  const int bufH = g_state.overlayHeight * scale;
  if (bufW <= 0 || bufH <= 0) return;
  const RECT first = paneRect(0, width, height);
  const RECT last = paneRect(std::max(g_layout - 1, 0), width, height);
  const int areaLeft = static_cast<int>(std::min<LONG>(first.left, last.left)) * scale;
  const int areaTop = static_cast<int>(std::min<LONG>(first.top, last.top)) * scale;
  const int areaRight = static_cast<int>(std::max<LONG>(first.right, last.right)) * scale;
  const int areaBottom = static_cast<int>(std::max<LONG>(first.bottom, last.bottom)) * scale;
  const int areaW = areaRight - areaLeft;
  const int areaH = areaBottom - areaTop;
  if (areaW <= 8 || areaH <= 8) return;
  int dstW = 150 * scale;
  dstW = std::min(dstW, areaW * 3 / 5);
  int dstH = std::max(1, dstW * kAegleumWatermarkHeight / kAegleumWatermarkWidth);
  if (dstH > areaH * 3 / 5) {
    dstH = std::max(1, areaH * 3 / 5);
    dstW = std::max(1, dstH * kAegleumWatermarkWidth / kAegleumWatermarkHeight);
  }
  const int dstX = areaLeft + (areaW - dstW) / 2;
  const int dstY = areaTop + (areaH - dstH) / 2;
  constexpr float kOpacity = 0.15f;
  auto* bits = static_cast<std::uint32_t*>(g_state.overlayBits);
  const int srcW = kAegleumWatermarkWidth;
  const int srcH = kAegleumWatermarkHeight;
  auto sample = [&](float sx, float sy, float* out) {
    sx = std::clamp(sx, 0.0f, static_cast<float>(srcW - 1));
    sy = std::clamp(sy, 0.0f, static_cast<float>(srcH - 1));
    const int x0 = static_cast<int>(sx);
    const int y0 = static_cast<int>(sy);
    const int x1 = std::min(x0 + 1, srcW - 1);
    const int y1 = std::min(y0 + 1, srcH - 1);
    const float fx = sx - static_cast<float>(x0);
    const float fy = sy - static_cast<float>(y0);
    float px[4][4];
    const int xs[2] = {x0, x1};
    const int ys[2] = {y0, y1};
    for (int j = 0; j < 2; ++j) {
      for (int i = 0; i < 2; ++i) {
        const std::uint8_t* p =
            kAegleumWatermarkRgba + (static_cast<std::size_t>(ys[j]) * srcW + xs[i]) * 4;
        const float a = p[3] / 255.0f;
        px[j * 2 + i][0] = p[0] * a;
        px[j * 2 + i][1] = p[1] * a;
        px[j * 2 + i][2] = p[2] * a;
        px[j * 2 + i][3] = a;
      }
    }
    for (int c = 0; c < 4; ++c) {
      const float top = px[0][c] + (px[1][c] - px[0][c]) * fx;
      const float bottom = px[2][c] + (px[3][c] - px[2][c]) * fx;
      out[c] = top + (bottom - top) * fy;
    }
  };
  for (int y = 0; y < dstH; ++y) {
    const int py = dstY + y;
    if (py < 0 || py >= bufH) continue;
    const float sy = (static_cast<float>(y) + 0.5f) * static_cast<float>(srcH) / static_cast<float>(dstH) - 0.5f;
    for (int x = 0; x < dstW; ++x) {
      const int px = dstX + x;
      if (px < 0 || px >= bufW) continue;
      const float sx = (static_cast<float>(x) + 0.5f) * static_cast<float>(srcW) / static_cast<float>(dstW) - 0.5f;
      float c[4];
      sample(sx, sy, c);
      if (c[3] <= 0.002f) continue;
      const float alpha = c[3] * kOpacity;
      const auto to8 = [](float v) {
        return static_cast<std::uint32_t>(std::clamp(std::lround(v), 0L, 255L));
      };
      const std::uint32_t r = to8(c[0] / c[3]);
      const std::uint32_t g = to8(c[1] / c[3]);
      const std::uint32_t b = to8(c[2] / c[3]);
      const std::uint32_t a = std::max<std::uint32_t>(to8(alpha * 255.0f), 2u);
      bits[static_cast<std::size_t>(py) * bufW + px] = (a << 24) | (r << 16) | (g << 8) | b;
    }
  }
}

// Перед отрисовкой панелей стираем подписи пустого кадра и кладём логотип.
void applyEmptyViewportOverlay(int width, int height) {
  if (!emptyViewport() || !g_state.overlayDc) return;
  GdiFlush();
  const int scale = g_state.overlayScale > 0 ? g_state.overlayScale : 1;
  const int bufW = g_state.overlayWidth * scale;
  const int bufH = g_state.overlayHeight * scale;
  auto* bits = static_cast<std::uint32_t*>(g_state.overlayBits);
  if (!bits) return;
  const RECT first = paneRect(0, width, height);
  const RECT last = paneRect(std::max(g_layout - 1, 0), width, height);
  const int left = std::clamp(static_cast<int>(std::min<LONG>(first.left, last.left)) * scale, 0, bufW);
  const int top = std::clamp(static_cast<int>(std::min<LONG>(first.top, last.top)) * scale, 0, bufH);
  const int right = std::clamp(static_cast<int>(std::max<LONG>(first.right, last.right)) * scale, 0, bufW);
  const int bottom = std::clamp(static_cast<int>(std::max<LONG>(first.bottom, last.bottom)) * scale, 0, bufH);
  for (int y = top; y < bottom; ++y) {
    for (int x = left; x < right; ++x) {
      bits[static_cast<std::size_t>(y) * bufW + x] = 0x00FF00FFu;  // ключ прозрачности
    }
  }
  drawEmptyWatermark(width, height);
}

void drawOverlay(HWND window) {
#ifdef _WIN32
  if (!g_state.overlayShader || !g_state.panelVertexShader) return;
#endif
  RECT rect{};
  GetClientRect(window, &rect);
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  if (width <= 0 || height <= 0) return;
  if (!ensureOverlaySurface(width, height)) return;
  const std::wstring signature = overlaySignature(width, height);
  const bool redraw = signature != g_state.overlaySignature;
  if (!redraw) { drawOverlayPass(width, height); return; }
  const std::wstring staticSignature = overlaySignature(width, height, false);
  // Изменился только номер среза, а статичная обвязка та же: перерисовываем
  // содержимое окон, а обвязку переносим из снимка.
  const bool sliceOnly = g_chromeCacheValid && !g_overlayStaticSignature.empty() &&
                         staticSignature == g_overlayStaticSignature &&
                         g_chromeAfter.size() == overlayPixelCount();
  HDC dc = g_state.overlayDc;
  if (sliceOnly && g_state.overlayBits) {
    // Fast direct clear of BGRA overlay buffer with chroma key (0xFFFF00FF)
    // avoids full-screen Cairo software FillRect on every 2D slice scroll tick.
    std::fill_n(static_cast<std::uint32_t*>(g_state.overlayBits), overlayPixelCount(), 0xFFFF00FFu);
  } else {
    const COLORREF key = RGB(255, 0, 255);
    HBRUSH background = CreateSolidBrush(key);
    FillRect(dc, &rect, background);
    DeleteObject(background);
  }
  HGDIOBJ oldFont = SelectObject(dc, g_state.panelFont ? g_state.panelFont : GetStockObject(DEFAULT_GUI_FONT));
  SetBkMode(dc, TRANSPARENT);

  // Пустое окно закрывает то, что могло остаться от общей серии.
  {
    HBRUSH emptyBrush = CreateSolidBrush(RGB(0, 0, 0));
    for (int i = 0; i < g_layout; ++i) {
      if (g_panes[i].layer != 2) continue;
      RECT pane = paneRect(i, width, height);
      FillRect(dc, &pane, emptyBrush);
    }
    DeleteObject(emptyBrush);
  }

  // Subtle 1px hairline viewport grid dividers + refined active pane border.
  if (g_layout > 1) {
    HPEN gridPen = CreatePen(PS_SOLID, 1, ui_tokens::kBorderPaneGrid);
    HGDIOBJ oldGridPen = SelectObject(dc, gridPen);
    HGDIOBJ oldGridBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    for (int i = 0; i < g_layout; ++i) {
      if (i == g_activePane) continue;
      const RECT r = paneRect(i, width, height);
      Rectangle(dc, r.left, r.top, r.right, r.bottom);
    }
    SelectObject(dc, oldGridBrush);
    SelectObject(dc, oldGridPen);
    DeleteObject(gridPen);

    const RECT pane = paneRect(g_activePane, width, height);
    HPEN pen = CreatePen(PS_SOLID, 2, ui_tokens::kAccentActivePane);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, pane.left + 1, pane.top + 1, pane.right - 1, pane.bottom - 1);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
  }

  const auto drawOne = [&](const Annotation& a, bool draft, int number) {
    if (a.pane >= g_layout) return;
    const PlaneView ownView = planeViewOf(a.pane, width, height);
    if (!draft && !annotationVisibleOnPlane(a, ownView)) return;
    const RECT pane = paneRect(a.pane, width, height);
    // Готовые линейка/ROI пересчитываются из пикселей среза с учётом зума и
    // сдвига панели; черновик — уже в экранных координатах.
    double sx0 = a.x0, sy0 = a.y0, sx1 = a.x1, sy1 = a.y1;
    if (!draft) annotationPaneRect(a, ownView, sx0, sy0, sx1, sy1);
    const int left = pane.left + static_cast<int>(std::lround(std::min(sx0, sx1)));
    const int right = pane.left + static_cast<int>(std::lround(std::max(sx0, sx1)));
    const int top = pane.top + static_cast<int>(std::lround(std::min(sy0, sy1)));
    const int bottom = pane.top + static_cast<int>(std::lround(std::max(sy0, sy1)));
    const bool lightBg = g_vol3d.visible && g_vol3d.mode == 2;
    const COLORREF colour = lightBg
                                ? (draft || a.selected ? RGB(210, 36, 48) : RGB(18, 92, 210))
                                : (draft || a.selected ? RGB(255, 255, 255) : RGB(255, 214, 64));
    HPEN pen = CreatePen(PS_SOLID, a.selected ? 3 : 2, colour);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    // Вспомогательная плашка подписи (читаема на светлом и тёмном фоне).
    const auto drawPillLabel = [&](int lx, int ly, const std::wstring& txt, COLORREF txtCol) {
      if (txt.empty()) return;
      SIZE sz{};
      GetTextExtentPoint32W(dc, txt.c_str(), static_cast<int>(txt.size()), &sz);
      const int bx = std::clamp(lx, static_cast<int>(pane.left) + 4,
                                std::max<int>(pane.left + 4, pane.right - sz.cx - 14));
      const int by = std::clamp(ly, static_cast<int>(pane.top) + 4,
                                std::max<int>(pane.top + 4, pane.bottom - sz.cy - 8));
      RECT pill{bx, by, bx + sz.cx + 10, by + sz.cy + 4};
      HBRUSH bg = CreateSolidBrush(RGB(14, 18, 24));
      HPEN bp = CreatePen(PS_SOLID, 1, txtCol);
      HGDIOBJ ob = SelectObject(dc, bg);
      HGDIOBJ op = SelectObject(dc, bp);
      RoundRect(dc, pill.left, pill.top, pill.right, pill.bottom, 5, 5);
      SelectObject(dc, op);
      SelectObject(dc, ob);
      DeleteObject(bp);
      DeleteObject(bg);
      SetTextColor(dc, txtCol);
      TextOutW(dc, pill.left + 5, pill.top + 2, txt.c_str(), static_cast<int>(txt.size()));
    };

    const auto toScreenPoints = [&](const Annotation& ann, bool isDraft) {
      std::vector<POINT> out;
      if (isDraft || !ann.hasPlane) {
        out.reserve(ann.screenPoints.size());
        for (const pet::Point2D& pt : ann.screenPoints) {
          out.push_back(POINT{pane.left + static_cast<int>(std::lround(pt.x)),
                              pane.top + static_cast<int>(std::lround(pt.y))});
        }
      } else {
        out.reserve(ann.planePoints.size());
        for (const pet::Point2D& pt : ann.planePoints) {
          double px = 0.0, py = 0.0;
          if (planePixelToScreen(ownView.area, ownView.scale, pt.x, pt.y, px, py)) {
            out.push_back(POINT{pane.left + static_cast<int>(std::lround(px)),
                                pane.top + static_cast<int>(std::lround(py))});
          }
        }
      }
      return out;
    };

    if (a.hasVolume) {
      // Форма VOI привязана к анатомии и рисуется отдельно на всех плоскостях.
    } else if (a.tool == kToolRuler) {
      MoveToEx(dc, pane.left + static_cast<int>(std::lround(sx0)),
               pane.top + static_cast<int>(std::lround(sy0)), nullptr);
      LineTo(dc, pane.left + static_cast<int>(std::lround(sx1)),
             pane.top + static_cast<int>(std::lround(sy1)));
    } else if (a.tool == kToolArea) {
      const std::vector<POINT> pts = toScreenPoints(a, draft);
      const COLORREF areaCol = (draft || a.selected) ? RGB(255, 255, 255) : RGB(72, 232, 168);
      if (pts.size() >= 2) {
        HPEN outlinePen = CreatePen(PS_SOLID, a.selected ? 5 : 4, RGB(12, 16, 22));
        HPEN areaPen = CreatePen(PS_SOLID, a.selected ? 3 : 2, areaCol);
        SelectObject(dc, outlinePen);
        if (pts.size() >= 3) Polygon(dc, pts.data(), static_cast<int>(pts.size()));
        else Polyline(dc, pts.data(), static_cast<int>(pts.size()));
        SelectObject(dc, areaPen);
        if (pts.size() >= 3) Polygon(dc, pts.data(), static_cast<int>(pts.size()));
        else Polyline(dc, pts.data(), static_cast<int>(pts.size()));
        SelectObject(dc, pen);
        DeleteObject(areaPen);
        DeleteObject(outlinePen);
        if (!a.text.empty()) {
          int minY = pts[0].y, sumX = 0;
          for (const POINT& pt : pts) { minY = std::min<int>(minY, pt.y); sumX += pt.x; }
          const int anchorX = sumX / static_cast<int>(pts.size()) - 40;
          drawPillLabel(anchorX, minY - 24, a.text, areaCol);
        }
      }
    } else if (a.tool == kToolAngle) {
      std::vector<POINT> pts = toScreenPoints(a, draft);
      if (draft && pts.size() < 3) {
        pts.push_back(POINT{pane.left + a.x1, pane.top + a.y1});
      }
      const COLORREF angCol = (draft || a.selected) ? RGB(255, 255, 255) : RGB(255, 208, 72);
      if (pts.size() >= 2) {
        HPEN outlinePen = CreatePen(PS_SOLID, a.selected ? 5 : 4, RGB(12, 16, 22));
        HPEN angPen = CreatePen(PS_SOLID, a.selected ? 3 : 2, angCol);
        SelectObject(dc, outlinePen);
        Polyline(dc, pts.data(), static_cast<int>(pts.size()));
        SelectObject(dc, angPen);
        Polyline(dc, pts.data(), static_cast<int>(pts.size()));
        HBRUSH dotBrush = CreateSolidBrush(angCol);
        HGDIOBJ ob = SelectObject(dc, dotBrush);
        for (const POINT& pt : pts) {
          Ellipse(dc, pt.x - 3, pt.y - 3, pt.x + 4, pt.y + 4);
        }
        SelectObject(dc, ob);
        DeleteObject(dotBrush);
        // Дуга угла и живая/итоговая подпись в градусах.
        if (pts.size() >= 3) {
          const double vx = pts[1].x, vy = pts[1].y;
          const double a1 = std::atan2(pts[0].y - vy, pts[0].x - vx);
          const double a2 = std::atan2(pts[2].y - vy, pts[2].x - vx);
          double diff = a2 - a1;
          constexpr double kPi = 3.14159265358979323846;
          while (diff > kPi) diff -= 2.0 * kPi;
          while (diff < -kPi) diff += 2.0 * kPi;
          const double len1 = std::hypot(pts[0].x - vx, pts[0].y - vy);
          const double len2 = std::hypot(pts[2].x - vx, pts[2].y - vy);
          const double rad = std::clamp(std::min(len1, len2) * 0.35, 10.0, 28.0);
          constexpr int kSegs = 16;
          POINT arcPts[kSegs + 1];
          for (int k = 0; k <= kSegs; ++k) {
            const double ang = a1 + diff * (static_cast<double>(k) / kSegs);
            arcPts[k].x = static_cast<LONG>(std::lround(vx + rad * std::cos(ang)));
            arcPts[k].y = static_cast<LONG>(std::lround(vy + rad * std::sin(ang)));
          }
          SelectObject(dc, angPen);
          Polyline(dc, arcPts, kSegs + 1);
          std::wstring degText = a.text;
          if (draft) {
            const double sx = g_state.viewPixelWidth > 0.0f ? static_cast<double>(g_state.viewPixelWidth) : 1.0;
            const double sy = g_state.viewPixelHeight > 0.0f ? static_cast<double>(g_state.viewPixelHeight) : 1.0;
            double ipx[3] = {static_cast<double>(pts[0].x), vx, static_cast<double>(pts[2].x)};
            double ipy[3] = {static_cast<double>(pts[0].y), vy, static_cast<double>(pts[2].y)};
            for (int k = 0; k < 3; ++k) {
              double ix = 0.0, iy = 0.0;
              if (screenToImage(a.pane, ipx[k] - pane.left, ipy[k] - pane.top, ownView.scale, ix, iy)) {
                ipx[k] = ix; ipy[k] = iy;
              }
            }
            const double deg = pet::angleDegrees({ipx[0], ipy[0]}, {ipx[1], ipy[1]}, {ipx[2], ipy[2]}, sx, sy);
            wchar_t degBuf[32];
            std::swprintf(degBuf, 32, L"%.1f°", deg);
            degText = degBuf;
          }
          const double midAng = a1 + diff * 0.5;
          const int lx = static_cast<int>(std::lround(vx + (rad + 14.0) * std::cos(midAng))) - 14;
          const int ly = static_cast<int>(std::lround(vy + (rad + 14.0) * std::sin(midAng))) - 10;
          drawPillLabel(lx, ly, degText, angCol);
        }
        SelectObject(dc, pen);
        DeleteObject(angPen);
        DeleteObject(outlinePen);
      }
    } else if (a.tool == kToolArrow) {
      const double ax0 = pane.left + sx0, ay0 = pane.top + sy0;
      const double ax1 = pane.left + sx1, ay1 = pane.top + sy1;
      const COLORREF arrCol = (draft || a.selected) ? RGB(255, 255, 255) : RGB(255, 196, 48);
      const pet::ArrowHead head = pet::computeArrowHead({ax0, ay0}, {ax1, ay1}, 15.0, 0.40);
      const POINT tipPoly[3] = {
          {static_cast<LONG>(std::lround(ax1)), static_cast<LONG>(std::lround(ay1))},
          {static_cast<LONG>(std::lround(head.left.x)), static_cast<LONG>(std::lround(head.left.y))},
          {static_cast<LONG>(std::lround(head.right.x)), static_cast<LONG>(std::lround(head.right.y))},
      };
      HPEN outlinePen = CreatePen(PS_SOLID, a.selected ? 5 : 4, RGB(12, 16, 22));
      HPEN arrPen = CreatePen(PS_SOLID, a.selected ? 3 : 2, arrCol);
      HBRUSH arrBrush = CreateSolidBrush(arrCol);
      SelectObject(dc, outlinePen);
      MoveToEx(dc, static_cast<int>(std::lround(ax0)), static_cast<int>(std::lround(ay0)), nullptr);
      LineTo(dc, static_cast<int>(std::lround(ax1)), static_cast<int>(std::lround(ay1)));
      SelectObject(dc, arrPen);
      MoveToEx(dc, static_cast<int>(std::lround(ax0)), static_cast<int>(std::lround(ay0)), nullptr);
      LineTo(dc, static_cast<int>(std::lround(ax1)), static_cast<int>(std::lround(ay1)));
      SelectObject(dc, outlinePen);
      SelectObject(dc, arrBrush);
      Polygon(dc, tipPoly, 3);
      SelectObject(dc, arrPen);
      Polygon(dc, tipPoly, 3);
      SelectObject(dc, GetStockObject(NULL_BRUSH));
      SelectObject(dc, pen);
      DeleteObject(arrBrush);
      DeleteObject(arrPen);
      DeleteObject(outlinePen);
    } else if (a.tool == kToolPencil) {
      const std::vector<POINT> pts = toScreenPoints(a, draft);
      const COLORREF penCol = (draft || a.selected) ? RGB(255, 255, 255) : RGB(96, 212, 255);
      if (pts.size() >= 2) {
        HPEN outlinePen = CreatePen(PS_SOLID, a.selected ? 5 : 4, RGB(12, 16, 22));
        HPEN strokePen = CreatePen(PS_SOLID, a.selected ? 3 : 2, penCol);
        SelectObject(dc, outlinePen);
        Polyline(dc, pts.data(), static_cast<int>(pts.size()));
        SelectObject(dc, strokePen);
        Polyline(dc, pts.data(), static_cast<int>(pts.size()));
        SelectObject(dc, pen);
        DeleteObject(strokePen);
        DeleteObject(outlinePen);
      }
    } else if (a.rect) {
      Rectangle(dc, left, top, right, bottom);
    } else {
      Ellipse(dc, left, top, right, bottom);
    }
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
    // t92u: концы выбранной линейки — за них тянут, чтобы изменить длину.
    if (!draft && a.selected && a.tool == kToolRuler && !a.hasVolume) {
      HBRUSH brush = CreateSolidBrush(RGB(96, 148, 240));
      HPEN handlePen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
      HGDIOBJ oldB = SelectObject(dc, brush);
      HGDIOBJ oldP = SelectObject(dc, handlePen);
      const LONG hx[2] = {pane.left + static_cast<int>(std::lround(sx0)),
                         pane.left + static_cast<int>(std::lround(sx1))};
      const LONG hy[2] = {pane.top + static_cast<int>(std::lround(sy0)),
                         pane.top + static_cast<int>(std::lround(sy1))};
      for (int e = 0; e < 2; ++e) {
        Ellipse(dc, hx[e] - 5, hy[e] - 5, hx[e] + 6, hy[e] + 6);
      }
      SelectObject(dc, oldP);
      SelectObject(dc, oldB);
      DeleteObject(handlePen);
      DeleteObject(brush);
    }
    // Ручки размера у выбранного ROI/сферы: иначе непонятно, за что тянуть.
    if (!draft && a.selected && (a.tool == kToolRoi || a.hasVolume)) {
      auto drawHandlesBox = [&](int l, int t, int r, int b) {
        const int cx = (l + r) / 2;
        const int cy = (t + b) / 2;
        const POINT pts[8] = {
            {l, t}, {cx, t}, {r, t}, {r, cy}, {r, b}, {cx, b}, {l, b}, {l, cy},
        };
        HBRUSH brush = CreateSolidBrush(RGB(96, 148, 240));
        HPEN handlePen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
        HGDIOBJ oldB = SelectObject(dc, brush);
        HGDIOBJ oldP = SelectObject(dc, handlePen);
        for (const POINT& p : pts) {
          Rectangle(dc, p.x - 4, p.y - 4, p.x + 5, p.y + 5);
        }
        SelectObject(dc, oldP);
        SelectObject(dc, oldB);
        DeleteObject(handlePen);
        DeleteObject(brush);
      };
      if (a.hasVolume) {
        const PlaneView own = planeViewOf(a.pane, width, height);
        double cpx = 0, cpy = 0, crx = 0, cry = 0;
        bool shapeRect = false;
        if (voiCrossSection(a, own, cpx, cpy, crx, cry, shapeRect)) {
          double sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
          if (planePixelToScreen(own.area, own.scale, cpx - crx, cpy - cry, sx0, sy0) &&
              planePixelToScreen(own.area, own.scale, cpx + crx, cpy + cry, sx1, sy1)) {
            drawHandlesBox(static_cast<int>(own.area.left + std::min(sx0, sx1)),
                           static_cast<int>(own.area.top + std::min(sy0, sy1)),
                           static_cast<int>(own.area.left + std::max(sx0, sx1)),
                           static_cast<int>(own.area.top + std::max(sy0, sy1)));
          }
        }
      } else {
        drawHandlesBox(left, top, right, bottom);
      }
    }
    // Ручки концов выбранной линейки: за них меняется длина.
    if (!draft && a.selected && a.tool == kToolRuler) {
      HBRUSH brush = CreateSolidBrush(RGB(96, 148, 240));
      HPEN handlePen = CreatePen(PS_SOLID, 1, RGB(255, 255, 255));
      HGDIOBJ oldB = SelectObject(dc, brush);
      HGDIOBJ oldP = SelectObject(dc, handlePen);
      const POINT ends[2] = {
          {pane.left + static_cast<int>(std::lround(sx0)),
           pane.top + static_cast<int>(std::lround(sy0))},
          {pane.left + static_cast<int>(std::lround(sx1)),
           pane.top + static_cast<int>(std::lround(sy1))},
      };
      for (const POINT& p : ends) Ellipse(dc, p.x - 5, p.y - 5, p.x + 6, p.y + 6);
      SelectObject(dc, oldP);
      SelectObject(dc, oldB);
      DeleteObject(handlePen);
      DeleteObject(brush);
    }
    bool labelVisible = draft || !a.hasVolume || a.pane == g_activePane;
    if (labelVisible && a.hasVolume && !draft) {
      // Рамка не пересекает текущий срез — цифры к этому кадру не относятся.
      const PlaneView own = planeViewOf(a.pane, width, height);
      double px = 0, py = 0, rx = 0, ry = 0;
      bool shapeRect = false;
      labelVisible = voiCrossSection(a, own, px, py, rx, ry, shapeRect);
    }
    if (!a.text.empty() && labelVisible && a.tool != kToolThresholdVoi &&
        a.tool != kToolArea && a.tool != kToolAngle && a.tool != kToolArrow && a.tool != kToolPencil) {
      // Данные измерения уходят в нижний список, а на фигуре остаётся только
      // номер: подпись рядом с VOI закрывала ровно ту анатомию, которую
      // обводили. Линейка — исключение, её длина нужна прямо на линии.
      if (a.tool == kToolRuler) {
        SetTextColor(dc, colour);
        TextOutW(dc, left + 3, top - 18, a.text.c_str(), static_cast<int>(a.text.size()));
      } else {
        int badgeX = left + 3;
        int badgeY = top - 18;
        // Сфера/VOI двигается по centreMm, а x0/y0 остаются от момента
        // создания — номер должен ехать вместе с сечением, а не висеть на месте.
        if (a.hasVolume) {
          const PlaneView own = planeViewOf(a.pane, width, height);
          double cpx = 0, cpy = 0, crx = 0, cry = 0;
          bool shapeRect = false;
          if (voiCrossSection(a, own, cpx, cpy, crx, cry, shapeRect)) {
            double sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
            if (planePixelToScreen(own.area, own.scale, cpx - crx, cpy - cry, sx0, sy0) &&
                planePixelToScreen(own.area, own.scale, cpx + crx, cpy + cry, sx1, sy1)) {
              badgeX = static_cast<int>(own.area.left + std::min(sx0, sx1)) + 3;
              badgeY = static_cast<int>(own.area.top + std::min(sy0, sy1)) - 18;
            }
          }
        }
        drawMeasurementBadge(dc, number, badgeX, badgeY, colour);
      }
    }
  };
  g_thresholdLabelRect = RECT{0, 0, 0, 0};
  for (std::size_t index = 0; index < g_annotations.size(); ++index) {
    drawOne(g_annotations[index], false, static_cast<int>(index) + 1);
  }
  if (g_toolDragging || g_angleDraftActive) drawOne(g_draft, true, 0);
  drawVoiProjections(dc, width, height);
  drawMeasurementList(dc, width, height);
  drawThresholdModeBar(dc, width, height);
  drawMapOverlays(dc, width, height);
  drawFusionScales(dc, width, height);
  drawPatientCards(dc, width, height);
  drawCursor3d(dc, width, height);
  drawReferenceLines(dc, width, height);
  drawOrientationLabels(dc, width, height);
  drawPaneCloseButtons(dc, width, height);
  drawPaneScrollbars(dc, width, height);

  // Гистограмма поверх разметки: она в правом нижнем углу и не закрывает
  // область, которую обводили.
  if (g_state.histogramVisible) drawHistogramPanel(dc, width, height);

  // Угловые подписи в духе настольных вьюеров: что открыто, где мы и каким
  // окном смотрим. В раскладке из нескольких окон подписи не рисуем, чтобы
  // они не наезжали друг на друга.
  g_suvChipRect = RECT{0, 0, 0, 0};
  // Панель серий отнимает место у кадров: угловые подписи и плашка шкалы
  // SUV должны начинаться правее неё, иначе они прячутся за сайдбаром.
  const int labelLeft = seriesPanelEffectiveVisible() && width >= kSeriesPanelWidth + 140
                            ? kSeriesPanelWidth + 12 : 12;
  if (g_layout == 1 && width > 420 && height > 200) {
    // Карточка пациента с 3-й строкой серии и толщины среза занимает верхние ~62 px.
    int topLine = contentTopY() + 68;
    SetTextColor(dc, RGB(186, 194, 208));
    // По каким данным посчитан SUV: вес, доза и время инъекции видны на кадре,
    // иначе цифра в ROI не проверяема.
    if (g_state.fusionLoaded && g_state.fusionVisible) {
      const pet::FusionParams& fusion = g_state.fusionParams;
      const std::wstring windowText =
          L"ПЭТ окно " + fmtNumber(fusion.lowPercentile, 0) + L"–" +
          fmtNumber(fusion.highPercentile, 1) + L"% · порог " +
          fmtNumber(fusion.thresholdPercentile, 0) + L"% ([ ] / Shift / Ctrl)";
      SetTextColor(dc, RGB(255, 214, 64));
      TextOutW(dc, labelLeft, topLine, windowText.c_str(), static_cast<int>(windowText.size()));
      topLine += 18;
      SetTextColor(dc, RGB(220, 228, 240));
      // Что именно стоит в множителе: вес тела или тощая масса. Обе цифры
      // нужны рядом, иначе SUVlbm не проверить по кадру.
      const pet::SuvCalibration& shown = displaySuv();
      std::wstring line = widen(pet::suvNormalizationName(shown.normalization));
      if (shown.available) {
        const double mass = shown.normalizedMassKg > 0.0 ? shown.normalizedMassKg
                                                         : g_state.fusionSeries.pet.weightKg;
        line += L": " + std::to_wstring(static_cast<int>(std::lround(mass))) + L" кг";
        if (shown.normalization == pet::SuvNormalization::LeanBodyMass) {
          line += L" LBM";
        }
        line += L" · доза " +
                std::to_wstring(
                    static_cast<int>(std::lround(g_state.fusionSeries.pet.totalDoseBq / 1e6))) +
                L" МБк";
        if (shown.decayCorrected) {
          line += L" · Δt " +
                  std::to_wstring(
                      static_cast<int>(std::lround(shown.elapsedSeconds / 60.0))) +
                  L" мин";
        }
        if (shown.unitsAssumed) line += L" · единицы приняты";
        // Оговорка важнее подробностей: без поправки на распад SUV занижен.
        if (!shown.massNote.empty()) line += L" · " + widen(shown.massNote);
        if (!shown.note.empty()) line += L" · " + widen(shown.note);
        if (g_state.suvMode == kSuvRaw) line += L" · сырые значения";
        // Подсказка прямо на кадре: как переключить шкалу, иначе U остаётся
        // невидимым хоткеем.
        if (g_state.suvMode == kSuvBw) line += L"  ·  U → SUVlbm";
        else if (g_state.suvMode == kSuvLbm) line += L"  ·  U → SUVbw";
      } else {
        line += L": " + widen(shown.note);
        if (g_state.suvMode == kSuvLbm && g_state.suv.available) {
          line += L" · есть SUVbw";
        }
      }
      SetTextColor(dc, RGB(176, 190, 210));
      TextOutW(dc, labelLeft, topLine, line.c_str(), static_cast<int>(line.size()));
      // Кликабельная плашка шкалы: подсказка «U» остаётся, но мышью понятнее.
      SIZE lineSize{};
      GetTextExtentPoint32W(dc, line.c_str(), static_cast<int>(line.size()), &lineSize);
      const int chipLeft = labelLeft + lineSize.cx + 14;
      if (chipLeft + 132 < width - 12) {
        // Режим видно и по цвету, и по подписи: синий SUVbw, зелёный
        // SUVlbm, серый сырые значения. Раньше все режимы выглядели
        // одинаково синей плашкой и было непонятно, что переключилось.
        const wchar_t* label = g_state.suvMode == kSuvLbm ? L"SUVlbm  U →"
                              : g_state.suvMode == kSuvBw ? L"SUVbw  U →" : L"сырые  U →";
        const COLORREF chipColour = g_state.suvMode == kSuvLbm ? RGB(30, 92, 62)
                                  : g_state.suvMode == kSuvBw ? RGB(44, 70, 110)
                                                              : RGB(62, 64, 70);
        const COLORREF chipBorder = g_state.suvMode == kSuvLbm ? RGB(96, 220, 150)
                                  : g_state.suvMode == kSuvBw ? RGB(96, 148, 240)
                                                              : RGB(150, 154, 162);
        g_suvChipRect = RECT{chipLeft, topLine - 2, chipLeft + 126, topLine + 17};
        HBRUSH chip = CreateSolidBrush(chipColour);
        HGDIOBJ previous = SelectObject(dc, chip);
        HPEN chipPen = CreatePen(PS_SOLID, 1, chipBorder);
        HGDIOBJ previousPen = SelectObject(dc, chipPen);
        RoundRect(dc, g_suvChipRect.left, g_suvChipRect.top, g_suvChipRect.right,
                  g_suvChipRect.bottom, 8, 8);
        SelectObject(dc, previousPen);
        SelectObject(dc, previous);
        DeleteObject(chipPen);
        DeleteObject(chip);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT chipText = g_suvChipRect;
        chipText.left += 8;
        DrawTextW(dc, label, -1, &chipText, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
      } else {
        g_suvChipRect = RECT{0, 0, 0, 0};
      }
    }

    // In 3D mode, the floating bottom dock & top-right status pill own the HUD.
    if (!g_vol3d.visible) {
      const std::wstring counter = std::to_wstring(g_state.sliceIndex + 1) + L" / " +
                                   std::to_wstring(g_state.sliceCount);
      SIZE cntSz{};
      GetTextExtentPoint32W(dc, counter.c_str(), static_cast<int>(counter.size()), &cntSz);
      RECT cntPill{labelLeft - 6, height - 28, labelLeft + cntSz.cx + 8, height - 8};
      ui_tokens::drawRoundedBox(dc, cntPill, 5, ui_tokens::kSurfaceHudPill,
                                ui_tokens::kBorderSubtle, 1);
      SetTextColor(dc, ui_tokens::kTextHud);
      DrawTextW(dc, counter.c_str(), -1, &cntPill, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

      const std::wstring windowText =
          L"W " + std::to_wstring(static_cast<int>(g_state.windowWidth)) + L"  ·  L " +
          std::to_wstring(static_cast<int>(g_state.windowLevel));
      SIZE windowSize{};
      GetTextExtentPoint32W(dc, windowText.c_str(), static_cast<int>(windowText.size()),
                            &windowSize);
      RECT wlPill{width - windowSize.cx - 24, height - 28, width - 10, height - 8};
      ui_tokens::drawRoundedBox(dc, wlPill, 5, ui_tokens::kSurfaceHudPill,
                                ui_tokens::kBorderSubtle, 1);
      SetTextColor(dc, ui_tokens::kTextHud);
      DrawTextW(dc, windowText.c_str(), -1, &wlPill, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
  }
  drawLoadProgress(dc, width, height);
  drawMapThresholdChip(dc, width, height);
  // Панель серий последней: она перекрывает угловые подписи под собой.
  if (sliceOnly) {
    SelectObject(dc, oldFont);
    applyChromeMask();
    applyEmptyViewportOverlay(width, height);
    uploadOverlayTexture(width, height);
    g_state.overlaySignature = signature;
    drawOverlayPass(width, height);
    return;
  }
  applyEmptyViewportOverlay(width, height);
  snapshotOverlay(g_chromeBefore);
  drawSeriesPanel(dc, width, height);
  drawLayoutPopup(dc, width);
  drawToolsPanel(dc, width, height);
  drawPacsPanel(dc, width, height);
  drawWorkspaceTabs(dc, width, height);
  drawModuleResultBar(dc, width, height);
  drawModuleReportPanel(dc, width, height);
  drawVol3dPanel(dc, width, height);
  drawCoregSubtractLegend(dc, width, height);
  drawCoregPanel(dc, width, height);
  drawUiMenu(dc, width, height);
  SelectObject(dc, oldFont);
  GdiFlush();
  snapshotOverlay(g_chromeAfter);
  captureChromeMask();
  g_overlayStaticSignature = staticSignature;

#ifdef _WIN32
  g_state.context->UpdateSubresource(g_state.overlayTexture, 0, nullptr, g_state.overlayBits,
                                     static_cast<UINT>(width) * 4, 0);
#else
  const int overlayScale = g_uiScale > 0 ? g_uiScale : 1;
  if (!glrender::upload(g_state.overlayTexture, width * overlayScale, height * overlayScale, GL_BGRA,
                         g_state.overlayBits, g_state.error)) return;
#endif
  g_state.overlaySignature = signature;
  drawOverlayPass(width, height);
}

// Вывод уже готовой текстуры оверлея одним треугольником.
std::wstring dicomDateHuman(const std::string& raw) {
  std::string text;
  for (char c : raw) {
    if (c >= '0' && c <= '9') text.push_back(c);
  }
  if (text.size() < 8) return widen(raw);
  return widen(text.substr(6, 2) + "." + text.substr(4, 2) + "." + text.substr(0, 4));
}

std::wstring dicomTimeHuman(const std::string& raw) {
  std::string digits;
  for (char c : raw) {
    if (c >= '0' && c <= '9') digits.push_back(c);
    else if (c == '.') break;
  }
  if (digits.size() < 4) return {};
  return widen(digits.substr(0, 2) + ":" + digits.substr(2, 2));
}

std::string effectiveScanDateRaw(const pet::DicomSeries& s) {
  auto valid8 = [](const std::string& d) {
    int n = 0;
    for (char c : d) if (c >= '0' && c <= '9') ++n;
    return n >= 8;
  };
  if (valid8(s.pet.acquisitionDate) && s.pet.acquisitionDate != s.studyDate) {
    return s.pet.acquisitionDate;
  }
  if (valid8(s.pet.seriesDate) && s.pet.seriesDate != s.studyDate) {
    return s.pet.seriesDate;
  }
  return s.studyDate;
}

std::wstring effectiveScanTime(const pet::DicomSeries& s) {
  std::wstring t = dicomTimeHuman(s.pet.acquisitionTime);
  if (t.empty()) t = dicomTimeHuman(s.pet.seriesTime);
  return t;
}

std::wstring dicomPatientName(const std::string& raw) {
  std::wstring name = widen(raw);
  for (wchar_t& c : name) {
    if (c == L'^') c = L' ';
  }
  while (!name.empty() && name.back() == L' ') name.pop_back();
  return name;
}

// Карточка пациента в каждом окне: ФИО, ID, дата рождения и дата исследования.
// Серия, которую сейчас показывает панель (для карточки пациента, названия
// серии и подписей): активная живёт в g_state, остальные — в слотах панелей.
const pet::DicomSeries* seriesForPaneInfo(int pane) {
  if (g_state.synthetic) return &g_state.series;
  if (pane < 0 || pane >= kMaxPanes) return nullptr;
  if (g_panes[pane].layer == 2) return nullptr;
  if (g_paneSeries[pane].loaded && g_activeSeriesPane != pane) {
    return &g_paneSeries[pane].series;
  }
  if (g_activeSeriesPane < 0 || g_activeSeriesPane == pane) return &g_state.series;
  if (g_activeSeriesPane >= 0 && g_activeSeriesPane < kMaxPanes) {
    return &g_paneSeries[g_activeSeriesPane].series;
  }
  return nullptr;
}

// Карточка пациента в каждом окне: ФИО, ID, дата рождения, дата исследования
// и (в многопанельной раскладке) название серии этого окна. Раньше все окна
// рисовали данные активной панели — с двумя исследованиями в раскладке это
// путало.
void drawPatientCards(HDC dc, int width, int height) {
  // Шрифт создаётся один раз: карточка рисуется каждый кадр.
  static HFONT cardFont = CreateFontW(-12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                      CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                      DEFAULT_PITCH, L"Segoe UI");
  // Проверяем, есть ли в раскладке разные серии с одинаковой датой
  // (например, два ПЭТ одного дня) — тогда добавляем время и #серии.
  bool duplicateDateAcrossPanes = false;
  bool duplicateDescAcrossPanes = false;
  for (int a = 0; a < g_layout; ++a) {
    if (g_coreg.subtract && a == g_coreg.subtractDisplayPane) continue;
    const pet::DicomSeries* sa = seriesForPaneInfo(a);
    if (!sa) continue;
    const std::string da = effectiveScanDateRaw(*sa);
    for (int b = a + 1; b < g_layout; ++b) {
      if (g_coreg.subtract && b == g_coreg.subtractDisplayPane) continue;
      const pet::DicomSeries* sb = seriesForPaneInfo(b);
      if (!sb || sa->seriesInstanceUid == sb->seriesInstanceUid) continue;
      if (!da.empty() && da == effectiveScanDateRaw(*sb)) duplicateDateAcrossPanes = true;
      if (!sa->description.empty() && sa->description == sb->description) duplicateDescAcrossPanes = true;
    }
  }
  for (int pane = 0; pane < g_layout; ++pane) {
    const pet::DicomSeries* series = seriesForPaneInfo(pane);
    if (series == nullptr) continue;
    std::wstring name = dicomPatientName(series->patientName);
    if (name.empty() && g_state.synthetic) name = L"demo";
    const std::wstring id = widen(series->patientId);
    const std::string scanDateRaw = effectiveScanDateRaw(*series);
    if (name.empty() && id.empty() && scanDateRaw.empty() &&
        series->description.empty()) {
      continue;
    }
    std::wstring line1 = name;
    if (!id.empty()) line1 += (line1.empty() ? L"" : L"  ·  ") + std::wstring(L"ID ") + id;
    std::wstring line2;
    if (!series->patientBirthDate.empty()) {
      line2 = L"ДР " + dicomDateHuman(series->patientBirthDate);
    }
    const bool isDiffPane = g_coreg.subtract && g_coreg.subtractDisplayPane == pane && g_layout >= 3;
    if (isDiffPane) {
      const pet::DicomSeries* sNew = seriesForPaneInfo(g_coreg.fixedPane);
      const pet::DicomSeries* sOld = seriesForPaneInfo(g_coreg.movingPane);
      std::wstring pairSpan;
      if (sNew && sOld) {
        const std::string dNew = effectiveScanDateRaw(*sNew);
        const std::string dOld = effectiveScanDateRaw(*sOld);
        if (!dNew.empty() && !dOld.empty() && dNew != dOld) {
          pairSpan = dicomDateHuman(dNew) + L" − " + dicomDateHuman(dOld);
        } else {
          const std::wstring tNew = effectiveScanTime(*sNew);
          const std::wstring tOld = effectiveScanTime(*sOld);
          if (!dNew.empty()) pairSpan = dicomDateHuman(dNew);
          if (!tNew.empty() && !tOld.empty() && tNew != tOld) {
            if (!pairSpan.empty()) pairSpan += L" · ";
            pairSpan += tNew + L" − " + tOld;
          } else if (!sNew->seriesNumber.empty() && !sOld->seriesNumber.empty() &&
                     sNew->seriesNumber != sOld->seriesNumber) {
            if (!pairSpan.empty()) pairSpan += L" · ";
            pairSpan += L"#" + widen(sNew->seriesNumber) + L" − #" + widen(sOld->seriesNumber);
          }
        }
      }
      if (!pairSpan.empty()) {
        if (!line2.empty()) line2 += L"  ·  ";
        line2 += pairSpan;
      } else if (!scanDateRaw.empty()) {
        if (!line2.empty()) line2 += L"  ·  ";
        line2 += L"иссл. " + dicomDateHuman(scanDateRaw);
      }
    } else if (!scanDateRaw.empty()) {
      if (!line2.empty()) line2 += L"  ·  ";
      line2 += L"иссл. " + dicomDateHuman(scanDateRaw);
      if (duplicateDateAcrossPanes) {
        const std::wstring t = effectiveScanTime(*series);
        if (!t.empty()) line2 += L" " + t;
      }
    }
    // В раскладке из нескольких окон угловых подписей нет — название серии
    // показываем третьей строкой карточки, у каждого окна своё. t74: в
    // корегистрации/вычитании добавляем роль окна (НОВОЕ / СТАРОЕ / РАЗНИЦА),
    // чтобы по датам исследований было видно, где что.
    std::wstring line3;
    std::wstring role;
    if (g_coreg.subtract && g_coreg.subtractDisplayPane >= 0 && g_layout >= 3) {
      if (pane == g_coreg.subtractDisplayPane) {
        role = L"РАЗНИЦА  Новое − Старое";
      } else if (pane == g_coreg.fixedPane) {
        role = L"НОВОЕ";
      } else if (pane == g_coreg.movingPane) {
        role = L"СТАРОЕ";
      }
    } else if (g_coreg.linkActive && g_layout >= 2) {
      if (pane == g_coreg.fixedPane) role = L"НОВОЕ";
      else if (pane == g_coreg.movingPane) role = L"СТАРОЕ";
    }
    if (!role.empty()) line3 = role;
    if (!isDiffPane) {
      if (g_layout > 1 && !series->description.empty()) {
        if (!line3.empty()) line3 += L"  ·  ";
        if ((duplicateDescAcrossPanes || duplicateDateAcrossPanes) && !series->seriesNumber.empty()) {
          line3 += L"#" + widen(series->seriesNumber) + L" ";
        }
        line3 += widen(series->description);
      } else if (g_layout == 1 && !series->description.empty()) {
        if (!line3.empty()) line3 += L"  ·  ";
        if (!series->seriesNumber.empty()) line3 += L"#" + widen(series->seriesNumber) + L" ";
        line3 += widen(series->description);
      }
      double thickMm = series->sliceThickness > 0.01 ? series->sliceThickness : 0.0;
      if (thickMm <= 0.01) thickMm = measuredSliceSpacing(*series);
      if (thickMm <= 0.01 && series->sliceSpacing > 0.01) thickMm = series->sliceSpacing;
      if (thickMm > 0.01) {
        wchar_t tbuf[32]{};
        std::swprintf(tbuf, 32, L"%.3f", thickMm);
        std::wstring tstr(tbuf);
        while (tstr.find(L'.') != std::wstring::npos && !tstr.empty() && tstr.back() == L'0') {
          tstr.pop_back();
        }
        if (!tstr.empty() && tstr.back() == L'.') tstr.pop_back();
        if (!line3.empty()) line3 += L"  ·  ";
        line3 += L"толщ. " + tstr + L" мм";
      }
    }

    const int saved = SaveDC(dc);
    const PlaneView view = planeViewOf(pane, width, height);
    IntersectClipRect(dc, view.area.left, view.area.top, view.area.right, view.area.bottom);
    HGDIOBJ previousFont = SelectObject(dc, cardFont);
    const int maxWidth = std::max(60, static_cast<int>(view.area.right - view.area.left) - 16);
    SIZE size1{}, size2{}, size3{};
    GetTextExtentPoint32W(dc, line1.c_str(), static_cast<int>(line1.size()), &size1);
    GetTextExtentPoint32W(dc, line2.c_str(), static_cast<int>(line2.size()), &size2);
    if (!line3.empty()) {
      GetTextExtentPoint32W(dc, line3.c_str(), static_cast<int>(line3.size()), &size3);
    }
    // t74: раньше в узком окне (compact) рисовалась только строка ФИО — ни даты
    // исследования, ни серии. Теперь строки не выбрасываются: текст просто
    // обрезается многоточием по ширине окна.
    const int widest = std::max({static_cast<int>(size1.cx), static_cast<int>(size2.cx),
                                 static_cast<int>(size3.cx)});
    const int boxWidth = std::min(maxWidth, widest + 12);
    const int rows = (line2.empty() && line3.empty()) ? 1 : (line3.empty() ? 2 : 3);
    const int boxHeight = rows == 1 ? 22 : (rows == 2 ? 40 : 58);
    RECT box{view.area.left + 8, view.area.top + 6,
             view.area.left + 8 + boxWidth + 4, view.area.top + 6 + boxHeight};
    ui_tokens::drawRoundedBox(dc, box, 6, ui_tokens::kSurfaceHudPill,
                              ui_tokens::kBorderSubtle, 1);
    SetTextColor(dc, ui_tokens::kTextPrimary);
    RECT lineRect = box;
    lineRect.left += 7;
    lineRect.right -= 7;
    lineRect.top += 2;
    DrawTextW(dc, line1.c_str(), -1, &lineRect,
              DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (!line2.empty()) {
      SetTextColor(dc, ui_tokens::kTextSecondary);
      lineRect.top = box.top + 20;
      DrawTextW(dc, line2.c_str(), -1, &lineRect,
                DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    if (!line3.empty()) {
      SetTextColor(dc, role.empty() ? ui_tokens::kTintView : ui_tokens::kTint3d);
      lineRect.top = box.top + 38;
      DrawTextW(dc, line3.c_str(), -1, &lineRect,
                DT_LEFT | DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    SelectObject(dc, previousFont);
    RestoreDC(dc, saved);
  }
}

void drawOverlayPass(int width, int height) {
#ifdef _WIN32
  D3D11_VIEWPORT viewport{};
  viewport.Width = static_cast<float>(width);
  viewport.Height = static_cast<float>(height);
  viewport.MaxDepth = 1.0f;
  g_state.context->RSSetViewports(1, &viewport);
  g_state.context->IASetInputLayout(nullptr);
  g_state.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  g_state.context->VSSetShader(g_state.panelVertexShader, nullptr, 0);
  g_state.context->PSSetShader(g_state.overlayShader, nullptr, 0);
  g_state.context->PSSetShaderResources(0, 1, &g_state.overlayView);
  g_state.context->PSSetSamplers(0, 1, &g_state.sampler);
  // Без blend-state альфа из BGRA-текстуры игнорируется: карта/маска всегда
  // непрозрачны, и ползунок прозрачности «не работает». Включаем SRC_ALPHA.
  if (g_state.overlayBlendState) {
    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    g_state.context->OMSetBlendState(g_state.overlayBlendState, blendFactor, 0xFFFFFFFFu);
  }
  g_state.context->Draw(3, 0);
  if (g_state.overlayBlendState) {
    g_state.context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
  }
#else
  g_state.drawOverlaySurface(width, height);
#endif
}

bool uploadMemoryMprSlice();

int g_renderOneCount = 0;

void renderOne(HWND window, const RECT& paneRect, int pane) {
  ++g_renderOneCount;
  if (!graphicsReady()) return;
  // Пустое окно: кадр уже очищен в чёрный, изображение не рисуем.
  if (emptyViewport()) {
    g_state.sliceDirty = false;
    return;
  }
  if (g_state.sliceDirty && g_state.series.color && !g_state.synthetic) {
    // Цветная серия: RGB-срез, окно/уровень не применяются.
    pet::DicomPixels pixels;
    std::string error;
    if (g_state.sliceIndex < 0 ||
        g_state.sliceIndex >= static_cast<int>(g_state.series.slices.size())) {
      g_state.sliceDirty = false;
      return;
    }
    const pet::DicomSlice& slice =
        g_state.series.slices[static_cast<std::size_t>(g_state.sliceIndex)];
    const bool loaded = pet::loadDicomSlice(slice.path, g_state.series, pixels, error, slice.frame) &&
                        pixels.color && uploadColourSlice(pixels.width, pixels.height, pixels.rgb.data());
    if (loaded) {
      g_state.sliceIsColour = true;
      g_state.sliceWidth = pixels.width;
      g_state.sliceHeight = pixels.height;
    } else if (!error.empty() && error != g_state.error) {
      g_state.error = error;
      showWarning(window, error, L"Aegleum: срез");
    }
    g_state.sliceDirty = false;
  }

  if (g_state.sliceDirty && g_state.mipMode) {
    g_state.traceDisplay = false;
    g_state.displayMip = false;
    g_state.sliceIsColour = true;
    // 3D tab: mode 2 = PET inverted MIP; else classic MIP(0)/VR(1).
    int mode = g_state.viewMode == 5 ? 1 : 0;
    if (g_vol3d.visible) {
      if (g_vol3d.mode == 3) mode = 3;
      else if (g_vol3d.mode == 2) mode = 2;
      else if (g_vol3d.mode == 1) mode = 1;
      else mode = 0;
    }
    std::string error;
    // Сначала видеокарта: она считает MIP, VR и Cinematic path tracing.
    bool done = (mode == 3) ? dispatchCinematic(error) : dispatchTrace(mode, error);
    if (mode == 3 && !done && g_vol3d.visible) {
      g_vol3d.status = L"Cinematic требует GPU (compute shader недоступен)";
    }
    // Under Wine, D3D11 CS often "succeeds" but leaves a cleared black UAV.
    // Prefer the CPU path for the 3D tab so MIP/VR are never a blank screen.
    if (done && g_vol3d.visible && runningOnWine()) {
      done = false;
      error = "wine: prefer CPU fallback for 3D tab";
    }
    if (done) {
      g_state.sliceWidth = g_state.traceWidth;
      g_state.sliceHeight = g_state.traceHeight;
      g_state.displayMip = true;
    } else if (mode == 2) {
      // CPU fallback: PET inverted MIP (Wine without CS 5.0, etc.)
      std::vector<std::uint8_t> rgb;
      int width = 0, height = 0;
      std::string cpuError;
      if (buildInvertedMipFrame(rgb, width, height, cpuError) &&
          uploadColourSlice(width, height, rgb.data())) {
        done = true;
        g_state.sliceWidth = width;
        g_state.sliceHeight = height;
        g_state.traceDisplay = false;
        g_state.displayMip = true;
        g_state.sliceIsColour = true;
      } else if (!cpuError.empty()) {
        error = cpuError;
      }
    } else if (mode == 1 || mode == 3) {
      std::vector<std::uint8_t> rgb;
      int width = 0;
      int height = 0;
      std::string cpuError;
      if (buildVrFrame(rgb, width, height, cpuError)) {
        done = uploadColourSlice(width, height, rgb.data());
        if (done) {
          g_state.sliceWidth = width;
          g_state.sliceHeight = height;
          g_state.traceDisplay = false;
        }
      } else if (!cpuError.empty()) {
        error = cpuError;
      }
    } else {
      std::int16_t* data = nullptr;
      int width = 0;
      int height = 0;
      std::string cpuError;
      if (buildMipFrame(data, width, height, cpuError) && data &&
          uploadSlice(width, height, data)) {
        done = true;
        g_state.sliceIsColour = false;
        g_state.sliceWidth = width;
        g_state.sliceHeight = height;
        g_state.displayMip = true;
      } else if (!cpuError.empty()) {
        error = cpuError;
      }
    }
    if (!done && !error.empty() && error != g_state.error) {
      g_state.error = error;
      showWarning(window, error, g_state.viewMode == 5 ? L"Aegleum: VR" : L"Aegleum: MIP");
    }
    if (g_vol3d.visible) {
      g_state.fusionDisplay = false;
      // CPU fallback кладёт кадр в colourView — это ок (sliceIsColour=true,
      // traceDisplay=false). GPU путь пишет в traceView (traceDisplay=true).
    }
    g_state.sliceDirty = false;
  }

  // Наложение ПЭТ на срез КТ.
  const int paneLayer = g_panes[std::clamp(pane, 0, kMaxPanes - 1)].layer;
  // Вычитание в режиме сравнения (link + movingGrid) — без обязательного фьюжна.
  const bool subtractPane =
      g_coreg.subtract && g_coreg.subtractDisplayPane >= 0 && pane == g_coreg.subtractDisplayPane;
  // t71u: в раскладке вычитания 1x3 путь фьюжна/разницы разрешён ТОЛЬКО окну
  // разницы. Раньше g_state.fusionSubtract (выставленный на активном окне 0)
  // заводил и окно 0 в buildFusionFrame: там без ПЭТ получалось
  // "no PET volume for fusion", серый срез не заливался, и окно 0 рисовало
  // оставшуюся в общей текстуре карту разницы окна 2.
  const bool subtractLayout = g_coreg.subtract && g_coreg.subtractDisplayPane >= 0;
  // t77u: во вкладке «3D» фьюжн/2D colourView запрещены — только GPU/CPU trace.
  const bool fusionWantedHere =
      g_vol3d.visible ? false
                     : (subtractLayout ? subtractPane
                     : (g_state.fusionVisible &&
                        (g_state.fusionLoaded ||
                         (g_state.fusionSubtract && g_coreg.linkActive &&
                          !g_coreg.movingGrid.empty())) &&
                        (g_state.fusionSubtract || (paneLayer != 0 && paneLayer != 2))));
  // t75: «фьюжн показан в этой панели» — локальный факт этого вызова. Раньше
  // ниже проверялся g_state.fusionDisplay, а он мог остаться true от ДРУГОЙ
  // панели, отрисованной раньше в том же кадре: тогда MPR этой панели не
  // пересчитывался и она показывала чужой цветной текстурой (скученная копия
  // фьюжна) или старый кадр.
  bool fusionShownHere = false;
  if (g_state.sliceDirty && fusionWantedHere && !g_state.series.color) {
    // Один и тот же кадр в нескольких окнах (axial 100 в трёх панелях и т. п.)
    // не пересчитываем: фьюжн на CPU дорог, а текстура уже содержит его.
    // t74: ключ — строка из ВСЕХ входов кадра. Раньше это была сумма с
    // коэффициентами: смена порога/палитры вычитания, ty/tz/rx/ry и окна ПЭТ
    // в неё не входили — карта вычитания не перестраивалась после «-/+ порог»
    // (число в панели менялось, а картинка — нет).
    std::wstring fusionKey;
    auto fk = [&](long long v) {
      fusionKey += std::to_wstring(v);
      fusionKey += L'|';
    };
    fk(g_frameEpoch);
    fk(paneLayer + 2);
    fk(g_state.viewMode);
    fk(g_state.viewMode == 0 ? g_state.sliceIndex : g_state.mprIndex);
    fk(static_cast<int>(g_state.map));
    fk(g_state.suvMode);
    fk(static_cast<long long>(g_state.windowWidth));
    fk(static_cast<long long>(g_state.windowLevel));
    fk(g_state.fusionSubtract ? 1 : 0);
    fk(g_state.fusionVisible ? 1 : 0);
    fk(g_state.fusionLoaded ? 1 : 0);
    const pet::FusionParams& fp = g_state.fusionParams;
    fk(static_cast<long long>(std::llround(fp.translateX * 100.0)));
    fk(static_cast<long long>(std::llround(fp.translateY * 100.0)));
    fk(static_cast<long long>(std::llround(fp.translateZ * 100.0)));
    fk(static_cast<long long>(std::llround(fp.rotateXDeg * 100.0)));
    fk(static_cast<long long>(std::llround(fp.rotateYDeg * 100.0)));
    fk(static_cast<long long>(std::llround(fp.rotateZDeg * 100.0)));
    fk(static_cast<long long>(std::llround(fp.lowPercentile * 100.0)));
    fk(static_cast<long long>(std::llround(fp.highPercentile * 100.0)));
    fk(static_cast<long long>(std::llround(fp.thresholdPercentile * 100.0)));
    fk(g_coreg.subtract ? 1 : 0);
    fk(g_coreg.subtractDisplayPane);
    fk(g_coreg.subtractMap);
    fk(static_cast<long long>(std::llround(g_coreg.subtractThreshold * 1000.0)));
    fk(static_cast<long long>(std::llround(g_coreg.subtractRange * 100.0)));
    fk(g_coreg.subtractPetsReady ? 1 : 0);
    fk(g_coreg.linkActive ? 1 : 0);
    fk(g_coreg.compareMode ? 1 : 0);
    fk(g_activeSeriesPane);
    static std::wstring lastFusionKey;
    static bool hasLastFusionKey = false;
    static long long lastFusionSerial = -1;
    static int lastFusionPane = -1;
    // Текстура общая. Соседнее окно могло залить в неё серый срез, не меняя
    // ключ фьюжна: тогда повторный показ того же кадра оставлял фьюжн пропавшим,
    // пока листание не меняло ключ.
    const bool fusionStillOnTexture =
        lastFusionPane == pane && lastFusionSerial == g_textureSerial && g_state.fusionDisplay;
    if (!hasLastFusionKey || fusionKey != lastFusionKey || !fusionStillOnTexture) {
      std::vector<std::uint8_t> rgb;
      int width = 0;
      int height = 0;
      std::string error;
      g_state.fusionDisplay = false;
      g_state.traceDisplay = false;
      const bool built = buildFusionFrame(rgb, width, height, error, paneLayer == 1) &&
                         uploadColourSlice(width, height, rgb.data());
      if (built) {
        g_state.sliceIsColour = true;
        g_state.fusionDisplay = true;
        g_state.sliceWidth = width;
        g_state.sliceHeight = height;
        lastFusionKey = fusionKey;
        hasLastFusionKey = true;
        lastFusionSerial = g_textureSerial;
        lastFusionPane = pane;
        fusionShownHere = true;
      } else {
        lastFusionKey.clear();
        hasLastFusionKey = false;
        lastFusionSerial = -1;
        lastFusionPane = -1;
        if (!error.empty() && error != g_state.error) {
          g_state.error = error;
          // t71u: нет ПЭТ — не блокируем окном, просто рисуем серый срез.
          if (error.find("no PET volume for fusion") == std::string::npos) {
            showWarning(window, error, L"Aegleum: фьюжн");
          }
        }
      }
      // Фьюжн/разница не построились и на текстуре его нет — ниже зальём
      // обычный серый срез, иначе окно покажет чужой кадр из общей текстуры.
      if (built || fusionStillOnTexture) g_state.sliceDirty = false;
      if (fusionStillOnTexture) fusionShownHere = true;
    } else {
      g_state.sliceDirty = false;
      fusionShownHere = fusionStillOnTexture;
    }
  }

  if (g_state.sliceDirty && !(g_state.viewMode >= 1 && g_state.viewMode <= 3)) {
    g_state.sliceIsColour = false;
    g_state.displayMip = false;
    // Возврат из MIP/VR к стеку: иначе на экране осталась бы 3D-картинка.
    g_state.traceDisplay = false;
    g_state.fusionDisplay = false;
    const std::int16_t* data = nullptr;
    int width = 0;
    int height = 0;
    std::string error;
    const pet::ColourMap drawMap = g_panes[std::clamp(pane, 0, kMaxPanes - 1)].map;
    const bool loaded = sliceFor(g_state.sliceIndex, data, width, height, error) && data &&
                        (drawMap == pet::ColourMap::Gray
                             ? uploadSlice(width, height, data)
                             : uploadMappedSlice(width, height, data, drawMap));
    if (loaded) {
      g_state.sliceIsColour = drawMap != pet::ColourMap::Gray;
      const std::size_t count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
      g_state.sliceMin = data[0];
      g_state.sliceMax = data[0];
      for (std::size_t i = 1; i < count; ++i) {
        g_state.sliceMin = std::min(g_state.sliceMin, static_cast<int>(data[i]));
        g_state.sliceMax = std::max(g_state.sliceMax, static_cast<int>(data[i]));
      }
      requestSlicePrefetch(g_state.sliceIndex);
    } else if (!error.empty() && error != g_state.error) {
      g_state.error = error;
      showWarning(window, error, L"Aegleum: срез");
    }
    g_state.sliceDirty = false;
  }

  // Фьюжн в MPR уже отрисован в цветную текстуру, второй раз резать объём
  // шейдером не нужно — иначе на экране окажется кадр без ПЭТ.
  g_state.mprDisplayFromSlice = false;
  if (g_state.viewMode >= 1 && g_state.viewMode <= 3 && !g_state.synthetic &&
      !g_state.series.color && !fusionShownHere) {
    // MPR-кадр серый (mprView): снимаем цветной флаг, иначе drawImage возьмёт
    // colourView от фьюжна другой панели («скученный фьюжн» в соседнем окне).
    g_state.sliceIsColour = false;
    g_state.fusionDisplay = false;
    bool mprOk = false;
    // NIfTI/memoryVolume: CPU-реформат (тот же, что currentPlane). На части
    // драйверов сагиттальный compute-MPR для memoryVolume давал чёрную панель.
    if (g_state.memoryVolume && !g_state.volumeVoxels.empty()) {
      if (uploadMemoryMprSlice()) {
        g_state.mprDisplayFromSlice = true;
        mprOk = true;
      }
    }
    if (!mprOk) {
      if (!dispatchMpr()) {
        // Видеокарта без compute: возвращаемся к стеку срезов, а не в пустое окно.
        g_state.viewMode = 0;
        g_state.mprIndex = 0;
        showWarning(window, g_state.error, L"Aegleum: MPR");
      }
    }
  }

  drawImage(window, paneRect, pane);
}

// Признак того, что кадр рисуется прямо сейчас: WM_PAINT может прийти
// посреди отрисовки (например, при перетаскивании окна), и вызывать render
// повторно из него нельзя.
bool g_rendering = false;

// Возвращает true, если кадр действительно выведен (главный цикл иначе
// усыпляется: busy-loop с Present на каждом проходе грузил CPU под Wine).
bool render(HWND window) {
  if (!graphicsReady()) return false;
  if (g_rendering) return false;
  g_rendering = true;
  struct RenderGuard {
    bool* flag;
    ~RenderGuard() { *flag = false; }
  } guard{&g_rendering};
  // Всё, что нажали с прошлого кадра, относится к активной панели.
  if (g_activePane < 0 || g_activePane >= g_layout) g_activePane = 0;
  storePane(g_activePane);

  RECT rect{};
  GetClientRect(window, &rect);
  const int width = std::max<LONG>(rect.right - rect.left, 1);
  const int height = std::max<LONG>(rect.bottom - rect.top, 1);
  // GTK на HiDPI даёт логические width/height, а буфер GdkWindow в uiScale
  // раз больше. Кадр рисуем в физических пикселях: иначе
  // gdk_cairo_draw_from_gl(buffer_scale=1) на окне scale=2 растягивает UV до
  // 2.0 и с GL_REPEAT получается сетка 2×2 из копий всего окна (а клики и
  // наведение при этом считаются в логических координатах и «съезжают»).
  int uiScale = 1;
#ifndef _WIN32
  uiScale = linuxWindowScale(window);
#endif
  g_uiScale = uiScale > 0 ? uiScale : 1;
  const int pixelWidth = width * uiScale;
  const int pixelHeight = height * uiScale;

#ifndef _WIN32
  if (!g_state.renderTarget.begin(pixelWidth, pixelHeight, g_state.error, uiScale)) return false;
#endif
  const std::wstring shared = sharedSignature(width, height);
  const bool full = !g_state.frameTexture || g_state.frameWidth != pixelWidth ||
                    g_state.frameHeight != pixelHeight || shared != g_state.sharedSignature ||
                    g_allPanesDirty;
  if (g_state.sliceDirty) g_paneDirty[g_activePane] = true;
  if (full) {
    for (int i = 0; i < g_layout; ++i) g_paneDirty[i] = true;
    g_state.sharedSignature = shared;
  }
  g_allPanesDirty = false;
  bool any = false;
  for (int i = 0; i < g_layout; ++i) {
    if (g_paneDirty[i]) any = true;
  }
  const bool panelChanged = panelSignature(width) != g_state.panelSignature;
  const bool overlayChanged = overlaySignature(width, height) != g_state.overlaySignature;
  if (!any && !panelChanged && !overlayChanged) {
    restorePaneView(g_activePane);
    g_state.sliceDirty = false;
    return false;    // кадр, панель и оверлей не изменились
  }

  const bool whiteBg = g_vol3d.visible && g_vol3d.mode == 2;
  const float clear[4] = {whiteBg ? 1.0f : 0.0f, whiteBg ? 1.0f : 0.0f, whiteBg ? 1.0f : 0.0f, 1.0f};
#ifdef _WIN32
  g_state.context->OMSetRenderTargets(1, &g_state.renderTarget, nullptr);
#endif
  if (full) {
#ifdef _WIN32
    g_state.context->ClearRenderTargetView(g_state.renderTarget, clear);
#else
    glClearBufferfv(GL_COLOR, 0, clear);
#endif
  } else {
    // Уже готовые панели берём из кэша и пересчитываем только грязную.
    drawCachedFrame(pixelWidth, pixelHeight);
  }
  for (int i = 0; i < g_layout; ++i) {
    if (!g_paneDirty[i]) continue;
    loadPane(i);     // сам помечает кадр грязным для renderOne
    renderOne(window, paneRect(i, width, height), i);
    storePane(i);
    g_paneDirty[i] = false;
  }
  restorePaneView(g_activePane);
  activatePaneSeries(g_activePane);
  g_state.sliceDirty = false;
  // Кэш снимаем до панели и оверлея: они рисуются заново каждый кадр.
  cacheFrame(pixelWidth, pixelHeight);

  drawPanel(window);
  drawOverlay(window);
#ifdef _WIN32
  g_state.swapChain->Present(1, 0);
#else
  linuxPresent(window, g_state.renderTarget.texture, pixelWidth, pixelHeight);
#endif

  LARGE_INTEGER now{};
  QueryPerformanceCounter(&now);
  const double delta = static_cast<double>(now.QuadPart - g_state.lastCounter.QuadPart) /
                       static_cast<double>(g_state.frequency.QuadPart);
  g_state.lastCounter = now;
  g_state.framesSinceTitle += 1;
  g_state.elapsedSinceTitle += delta;
  if (g_state.elapsedSinceTitle >= 0.5) {
    const double fps = g_state.framesSinceTitle / g_state.elapsedSinceTitle;
    updateTitle(window, fps);
    g_state.framesSinceTitle = 0;
    g_state.elapsedSinceTitle = 0.0;
  }
  return true;
}

void syncSlicesFromActive();

void step(int deltaSlices) {
  if (g_activePane >= 0 && g_activePane < kMaxPanes && g_panes[g_activePane].layer == 2) return;
  if (g_state.mipMode) return;   // в 3D колесо не листает срезы
  if (g_state.viewMode >= 1 && g_state.viewMode <= 3) {
    const int limit = mprSliceCount();
    if (limit <= 0) return;
    const int next = std::clamp(g_state.mprIndex + deltaSlices, 0, limit - 1);
    if (next != g_state.mprIndex) {
      g_state.mprIndex = next;
      g_state.sliceDirty = true;   // без этого колесо «не работало» в MPR
      syncSlicesFromActive();
    }
    return;
  }
  if (g_state.sliceCount <= 0) return;
  const int next = std::clamp(g_state.sliceIndex + deltaSlices, 0, g_state.sliceCount - 1);
  if (next != g_state.sliceIndex) {
    g_state.sliceIndex = next;
    g_state.sliceDirty = true;
    if (g_activePane >= 0 && g_activePane < kMaxPanes) {
      g_panes[g_activePane].sliceIndex = next;
      g_paneDirty[g_activePane] = true;
    }
    syncSlicesFromActive();
  }
}


// --- Измерения: перевод координат, данные плоскости и подписи ------------

void scrollSlab(int direction) {
  const double stepMm = std::max(1.0, static_cast<double>(sliceSpacingMm()) * 2.0);
  g_state.mipSlabOffsetMm = std::clamp(
      g_state.mipSlabOffsetMm + static_cast<double>(direction) * stepMm, -200.0, 200.0);
  g_state.sliceDirty = true;
}

std::wstring fmtNumber(double value, int digits = 1) {
  wchar_t buffer[64];
  std::swprintf(buffer, 64, L"%.*f", digits, value);
  return buffer;
}

struct PlaneData {
  std::vector<std::int16_t> pixels;
  int width = 0;
  int height = 0;
  double spacingX = 1.0;
  double spacingY = 1.0;
  bool valid = false;
};

// Плоскость под курсором: срез из кэша или реформат из объёма. В 3D (MIP/VR)
// плоской картинки с физическими координатами нет — там работает VOI по объёму.
PlaneData currentPlane() {
  PlaneData result;
  if (g_state.viewMode >= 1 && g_state.viewMode <= 3 && !g_state.volumeVoxels.empty() &&
      g_state.volumeWidth > 0 && g_state.volumeHeight > 0 && g_state.volumeDepth > 0) {
    const MprAxes axes = mprAxes(g_state.viewMode);
    result.width = axisSize(axes.u.axis);
    result.height = axisSize(axes.v.axis);
    if (result.width <= 0 || result.height <= 0) return result;
    result.spacingX = axisSpacing(axes.u.axis);
    result.spacingY = axisSpacing(axes.v.axis);
    result.pixels.resize(static_cast<std::size_t>(result.width) * result.height);
    const int dimensions[3] = {g_state.volumeWidth, g_state.volumeHeight, g_state.volumeDepth};
    const int fixed = g_state.mprIndex;
    for (int y = 0; y < result.height; ++y) {
      const int vCoord = axes.vFlip ? result.height - 1 - y : y;
      for (int x = 0; x < result.width; ++x) {
        const int uCoord = axes.u.sign < 0 ? result.width - 1 - x : x;
        int coordinates[3] = {0, 0, 0};
        coordinates[axes.fixedAxis] = fixed;
        coordinates[axes.u.axis] = uCoord;
        coordinates[axes.v.axis] = vCoord;
        if (coordinates[0] < 0 || coordinates[0] >= dimensions[0] ||
            coordinates[1] < 0 || coordinates[1] >= dimensions[1] ||
            coordinates[2] < 0 || coordinates[2] >= dimensions[2]) continue;
        const std::size_t index =
            (static_cast<std::size_t>(coordinates[2]) * g_state.volumeHeight +
             coordinates[1]) * g_state.volumeWidth + coordinates[0];
        if (index >= g_state.volumeVoxels.size()) continue;
        result.pixels[static_cast<std::size_t>(y) * result.width + x] =
            g_state.volumeVoxels[index];
      }
    }
    result.valid = true;
    return result;
  }
  if (g_state.viewMode == 0) {
    const std::int16_t* data = nullptr;
    int width = 0, height = 0;
    std::string error;
    if (!sliceFor(g_state.sliceIndex, data, width, height, error) || !data || width <= 0 ||
        height <= 0) return result;
    result.width = width;
    result.height = height;
    result.spacingX = g_state.series.columnSpacing > 0.001 ? g_state.series.columnSpacing : 1.0;
    result.spacingY = g_state.series.pixelSpacing > 0.001 ? g_state.series.pixelSpacing : 1.0;
    result.pixels.assign(data, data + static_cast<std::size_t>(width) * height);
    result.valid = true;
  }
  return result;
}

int densestMprIndex() {
  // Для редких карт (AI/z-stat) срединная сагиттальная плоскость может быть
  // пустой (межполушарная щель). Берём срез с максимальной энергией вдоль
  // фиксированной оси, иначе панель выглядит «сломанной».
  const MprAxes axes = mprAxes(g_state.viewMode);
  const int fixed = axes.fixedAxis;
  const int limit = axisSize(fixed);
  if (limit <= 0 || g_state.volumeVoxels.empty()) return 0;
  const int w = g_state.volumeWidth;
  const int h = g_state.volumeHeight;
  const int d = g_state.volumeDepth;
  // Воздух КТ (−1000) даёт большую сумму модулей и выигрывал у ткани.
  // Считаем только значения выше воздуха; если сигнала нет — остаётся центр.
  double best = 0.0;
  int bestIndex = limit / 2;
  const auto add = [](double& energy, std::int16_t value) {
    if (value > -200) energy += static_cast<double>(value) + 200.0;
  };
  for (int i = 0; i < limit; ++i) {
    double energy = 0.0;
    if (fixed == 0) {
      for (int z = 0; z < d; ++z)
        for (int y = 0; y < h; ++y) {
          add(energy, g_state.volumeVoxels[(static_cast<std::size_t>(z) * h + y) * w + i]);
        }
    } else if (fixed == 1) {
      for (int z = 0; z < d; ++z)
        for (int x = 0; x < w; ++x) {
          add(energy, g_state.volumeVoxels[(static_cast<std::size_t>(z) * h + i) * w + x]);
        }
    } else {
      for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
          add(energy, g_state.volumeVoxels[(static_cast<std::size_t>(i) * h + y) * w + x]);
        }
    }
    if (energy > best) {
      best = energy;
      bestIndex = i;
    }
  }
  return bestIndex;
}

bool uploadMemoryMprSlice() {
  if (!g_state.memoryVolume || g_state.volumeVoxels.empty()) return false;
  if (g_state.viewMode < 1 || g_state.viewMode > 3) return false;
  if (g_state.mprCenterPending) {
    g_state.mprIndex = densestMprIndex();
    g_state.mprCenterPending = false;
  }
  const int limit = mprSliceCount();
  if (limit > 0) g_state.mprIndex = std::clamp(g_state.mprIndex, 0, limit - 1);
  PlaneData plane = currentPlane();
  if (!plane.valid || plane.pixels.empty()) return false;
  if (!uploadSlice(plane.width, plane.height, plane.pixels.data())) return false;
  g_state.sliceIsColour = false;
  g_state.sliceWidth = plane.width;
  g_state.sliceHeight = plane.height;
  g_state.viewPixelWidth = static_cast<float>(plane.spacingX);
  g_state.viewPixelHeight = static_cast<float>(plane.spacingY);
  return true;
}

// Экранные координаты панели → пиксели изображения (тот же letterbox, что
// в пиксельном шейдере: imageUv = (screenUv - 0.5) / scale + 0.5).
bool screenToImage(int pane, double sx, double sy, const PaneScale& scale,
                   double& px, double& py) {
  RECT client{};
  GetClientRect(g_state.window, &client);
  const RECT area = paneRect(pane, client.right - client.left, client.bottom - client.top);
  const double width = static_cast<double>(std::max<LONG>(area.right - area.left, 1));
  const double height = static_cast<double>(std::max<LONG>(area.bottom - area.top, 1));
  if (scale.scaleX <= 0.0f || scale.scaleY <= 0.0f) return false;
  px = ((sx / width - 0.5 - scale.panX) / scale.scaleX + 0.5) * scale.viewWidth;
  py = ((sy / height - 0.5 - scale.panY) / scale.scaleY + 0.5) * scale.viewHeight;
  return true;
}

// Пиксель плоскости → точка в мм LPS по готовой геометрии основы.
// Не требует загруженного 3D CPU-объёма основы: на 2D-фьюжне (например,
// сшитый AutoBind МРТ + ПЭТ) volumeWidth/Height/Depth ещё нулевые, а геометрия
// серии и объём ПЭТ уже в памяти.
bool planePixelToMm(const pet::VolumeGrid& ct, double px, double py, bool exact, double out[3]) {
  if (ct.width <= 0 || ct.height <= 0 || ct.depth <= 0) return false;
  const int dims[3] = {ct.width, ct.height, ct.depth};
  if (!exact) {
    int coordinates[3] = {0, 0, 0};
    if (g_state.viewMode >= 1 && g_state.viewMode <= 3) {
      const MprAxes axes = mprAxes(g_state.viewMode);
      const int outWidth = dims[axes.u.axis];
      const int outHeight = dims[axes.v.axis];
      const int uCoord = std::clamp(axes.u.sign < 0 ? outWidth - 1 - static_cast<int>(px)
                                                    : static_cast<int>(px),
                                    0, std::max(outWidth - 1, 0));
      const int vCoord = std::clamp(axes.vFlip ? outHeight - 1 - static_cast<int>(py)
                                               : static_cast<int>(py),
                                    0, std::max(outHeight - 1, 0));
      coordinates[axes.fixedAxis] = std::clamp(g_state.mprIndex, 0, std::max(dims[axes.fixedAxis] - 1, 0));
      coordinates[axes.u.axis] = uCoord;
      coordinates[axes.v.axis] = vCoord;
    } else if (g_state.viewMode == 0) {
      coordinates[0] = std::clamp(static_cast<int>(px), 0, ct.width - 1);
      coordinates[1] = std::clamp(static_cast<int>(py), 0, ct.height - 1);
      coordinates[2] = std::clamp(g_state.sliceIndex, 0, ct.depth - 1);
    } else {
      // В 3D нет однозначной привязки экранной точки к вокселю: центр объёма.
      coordinates[0] = ct.width / 2;
      coordinates[1] = ct.height / 2;
      coordinates[2] = ct.depth / 2;
    }
    pet::volumePointMm(ct, coordinates[0], coordinates[1], coordinates[2], out);
    return true;
  }
  double voxel[3] = {0, 0, 0};
  if (g_state.viewMode >= 1 && g_state.viewMode <= 3) {
    const MprAxes axes = mprAxes(g_state.viewMode);
    const int outWidth = dims[axes.u.axis];
    const int outHeight = dims[axes.v.axis];
    voxel[axes.fixedAxis] = static_cast<double>(g_state.mprIndex);
    voxel[axes.u.axis] = axes.u.sign < 0 ? outWidth - 1 - px : px;
    voxel[axes.v.axis] = axes.vFlip ? outHeight - 1 - py : py;
  } else if (g_state.viewMode == 0) {
    voxel[0] = px;
    voxel[1] = py;
    voxel[2] = static_cast<double>(g_state.sliceIndex);
  } else {
    voxel[0] = ct.width / 2.0;
    voxel[1] = ct.height / 2.0;
    voxel[2] = ct.depth / 2.0;
  }
  gridPointMm(ct, voxel, out);
  return true;
}

// Пиксель плоскости → точка в мм LPS. Для MPR используется та же раскладка
// осей, что и в compute-шейдере / makeFusionPlane.
bool imageToMm(double px, double py, double out[3]) {
  const pet::VolumeGrid ct = ctGeometry();
  return planePixelToMm(ct, px, py, false, out);
}

// Точный перевод дробного пикселя в мм (без static_cast<int>): центр VOI
// ставился на полпикселя левее/выше места клика — «смещается чуть вправо».
bool imageToMmExact(double px, double py, double out[3]) {
  const pet::VolumeGrid ct = ctGeometry();
  return planePixelToMm(ct, px, py, true, out);
}

bool petLayerActive() {
  return g_state.fusionLoaded && g_state.fusionVisible && !g_state.fusionVolume.voxels.empty();
}

// Относится ли окно к ПЭТ: фьюжн (основа + ПЭТ), только ПЭТ-слой или сама
// серия ПЭТ. Шкала SUV и переключатели % / SUVbw / SUVlbm нужны только таким
// окнам: в соседнем окне с МРТ/КТ они ни при чём.
bool paneFusionLoaded(int pane) {
  if (pane < 0 || pane >= kMaxPanes) return false;
  if (g_activeSeriesPane == pane) return g_state.fusionLoaded;
  if (g_activeSeriesPane < 0 && pane == g_activePane) return g_state.fusionLoaded;
  return g_paneFusion[pane].loaded;
}

bool paneShowsPet(int pane) {
  if (pane < 0 || pane >= g_layout || pane >= kMaxPanes) return false;
  const int layer = g_panes[pane].layer;
  if (layer == 2) return false;
  if (layer == 1) return true;
  if (layer == -1) return paneFusionLoaded(pane);
  if (pane == g_activePane) return g_state.series.modality == "PT";
  return g_paneSeries[pane].loaded && g_paneSeries[pane].series.modality == "PT";
}

// ПЭТ-статистика по эллипсу на текущей плоскости: каждый пиксель переводим в
// координаты пациента и трилинейно сэмплируем в объёме ПЭТ. Иначе ROI мерил
// бы КТ, на котором ПЭТ нарисован, и цифры были бы не про метаболизм.
bool roiEllipsePet(const PlaneData& plane, double cx, double cy, double rx, double ry,
                   pet::MeasurementStats& out) {
  if (!petLayerActive() || plane.width <= 0 || plane.height <= 0 || rx <= 0.0 || ry <= 0.0) {
    return false;
  }
  const pet::VolumeGrid ct = ctGeometry();
  if (ct.width <= 0 || ct.height <= 0 || ct.depth <= 0) return false;
  if (g_state.viewMode == 0) {
    out = pet::roiEllipseOnSlice(ct, g_state.sliceIndex, g_state.fusionVolume, cx, cy, rx, ry);
    return out.valid;
  }
  std::vector<double> values;
  const int x0 = std::max(0, static_cast<int>(std::floor(cx - rx)));
  const int x1 = std::min(plane.width - 1, static_cast<int>(std::ceil(cx + rx)));
  const int y0 = std::max(0, static_cast<int>(std::floor(cy - ry)));
  const int y1 = std::min(plane.height - 1, static_cast<int>(std::ceil(cy + ry)));
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      const double dx = (static_cast<double>(x) + 0.5 - cx) / rx;
      const double dy = (static_cast<double>(y) + 0.5 - cy) / ry;
      if (dx * dx + dy * dy > 1.0) continue;
      double point[3];
      if (!planePixelToMm(ct, static_cast<double>(x), static_cast<double>(y), false, point)) {
        continue;
      }
      double value = 0.0;
      if (!pet::sampleVolumeMm(g_state.fusionVolume, point, value)) continue;
      values.push_back(value);
    }
  }
  if (values.empty()) return false;
  out = pet::collectValues(values, plane.spacingX * plane.spacingY);
  return out.valid;
}

// Прямоугольный ROI по ПЭТ: те же координаты пациента, что и у эллипса,
// поэтому на фьюжне значение не зависит от геометрии КТ под ним.
bool roiRectanglePet(const PlaneData& plane, double left, double top, double right,
                     double bottom, pet::MeasurementStats& out) {
  if (!petLayerActive() || plane.width <= 0 || plane.height <= 0) return false;
  const pet::VolumeGrid ct = ctGeometry();
  if (ct.width <= 0 || ct.height <= 0 || ct.depth <= 0) return false;
  if (g_state.viewMode == 0) {
    out = pet::roiRectangleOnSlice(ct, g_state.sliceIndex, g_state.fusionVolume, left, top, right,
                                   bottom);
    return out.valid;
  }
  const int x0 = std::max(0, static_cast<int>(std::floor(left)));
  const int x1 = std::min(plane.width - 1, static_cast<int>(std::ceil(right)) - 1);
  const int y0 = std::max(0, static_cast<int>(std::floor(top)));
  const int y1 = std::min(plane.height - 1, static_cast<int>(std::ceil(bottom)) - 1);
  std::vector<double> values;
  for (int y = y0; y <= y1; ++y) {
    for (int x = x0; x <= x1; ++x) {
      double point[3];
      if (!planePixelToMm(ct, static_cast<double>(x), static_cast<double>(y), false, point)) {
        continue;
      }
      double value = 0.0;
      if (!pet::sampleVolumeMm(g_state.fusionVolume, point, value)) continue;
      values.push_back(value);
    }
  }
  if (values.empty()) return false;
  out = pet::collectValues(values, plane.spacingX * plane.spacingY);
  return out.valid;
}

// Произвольный контур ROI (kToolArea) по ПЭТ на фьюжне.
bool roiPolygonPet(const PlaneData& plane, const std::vector<pet::Point2D>& poly,
                   pet::MeasurementStats& out) {
  if (!petLayerActive() || plane.width <= 0 || plane.height <= 0 || poly.size() < 3) return false;
  const pet::VolumeGrid ct = ctGeometry();
  if (ct.width <= 0 || ct.height <= 0 || ct.depth <= 0) return false;
  double minX = poly[0].x, maxX = poly[0].x;
  double minY = poly[0].y, maxY = poly[0].y;
  for (const pet::Point2D& p : poly) {
    minX = std::min(minX, p.x);
    maxX = std::max(maxX, p.x);
    minY = std::min(minY, p.y);
    maxY = std::max(maxY, p.y);
  }
  const int x0 = std::clamp(static_cast<int>(std::floor(minX)), 0, plane.width - 1);
  const int x1 = std::clamp(static_cast<int>(std::ceil(maxX)), 0, plane.width - 1);
  const int y0 = std::clamp(static_cast<int>(std::floor(minY)), 0, plane.height - 1);
  const int y1 = std::clamp(static_cast<int>(std::ceil(maxY)), 0, plane.height - 1);
  std::vector<double> values;
  for (int y = y0; y <= y1; ++y) {
    const double py = static_cast<double>(y) + 0.5;
    for (int x = x0; x <= x1; ++x) {
      const double px = static_cast<double>(x) + 0.5;
      if (!pet::pointInPolygon(px, py, poly)) continue;
      double point[3];
      if (!planePixelToMm(ct, static_cast<double>(x), static_cast<double>(y), false, point)) {
        continue;
      }
      double value = 0.0;
      if (!pet::sampleVolumeMm(g_state.fusionVolume, point, value)) continue;
      values.push_back(value);
    }
  }
  if (values.empty()) return false;
  out = pet::collectValues(values, plane.spacingX * plane.spacingY);
  out.extent = pet::polygonAreaMm2(poly, plane.spacingX, plane.spacingY);
  return out.valid;
}

// Геометрия КТ-объёма без копирования самих вокселей: она одна и та же для
// перевода координат, MPR и отрисовки контуров.
pet::VolumeGrid ctGeometry() {
  pet::VolumeGrid grid;
  const int w = g_state.volumeWidth > 0 ? g_state.volumeWidth
              : (g_state.series.width > 0 ? g_state.series.width : g_state.sliceWidth);
  const int h = g_state.volumeHeight > 0 ? g_state.volumeHeight
              : (g_state.series.height > 0 ? g_state.series.height : g_state.sliceHeight);
  const int d = g_state.volumeDepth > 0 ? g_state.volumeDepth
              : (g_state.sliceCount > 0 ? g_state.sliceCount
                                        : static_cast<int>(g_state.series.slices.size()));
  pet::fillVolumeGeometry(g_state.series, w, h, d, grid);
  grid.spacingZ = sliceSpacingMm();
  return grid;
}

// Геометрия конкретной панели. Своя серия лежит либо в g_state (если панель
// активна), либо в слоте; общая серия при активной чужой панели «припаркована»
// в слоте активной панели.
PaneGeom geomForPane(int pane) {
  PaneGeom geom;
  if (pane >= 0 && pane < kMaxPanes && g_panes[pane].layer == 2) return geom;
  const bool ownSlot = pane >= 0 && pane < kMaxPanes && g_paneSeries[pane].loaded &&
                       g_activeSeriesPane != pane;
  if (ownSlot) {
    geom.series = &g_paneSeries[pane].series;
    geom.width = g_paneSeries[pane].volumeWidth > 0 ? g_paneSeries[pane].volumeWidth
                                                    : geom.series->width;
    geom.height = g_paneSeries[pane].volumeHeight > 0 ? g_paneSeries[pane].volumeHeight
                                                      : geom.series->height;
    geom.depth = g_paneSeries[pane].volumeDepth > 0
                     ? g_paneSeries[pane].volumeDepth
                     : static_cast<int>(geom.series->slices.size());
  } else if (g_activeSeriesPane < 0 || g_activeSeriesPane == pane) {
    geom.series = &g_state.series;
    geom.width = g_state.volumeWidth > 0 ? g_state.volumeWidth : g_state.series.width;
    geom.height = g_state.volumeHeight > 0 ? g_state.volumeHeight : g_state.series.height;
    geom.depth = g_state.volumeDepth > 0 ? g_state.volumeDepth
                                         : static_cast<int>(g_state.series.slices.size());
  } else if (g_activeSeriesPane >= 0 && g_activeSeriesPane < kMaxPanes) {
    const PaneSeries& parked = g_paneSeries[g_activeSeriesPane];
    geom.series = &parked.series;
    geom.width = parked.volumeWidth > 0 ? parked.volumeWidth : parked.series.width;
    geom.height = parked.volumeHeight > 0 ? parked.volumeHeight : parked.series.height;
    geom.depth = parked.volumeDepth > 0 ? parked.volumeDepth
                                        : static_cast<int>(parked.series.slices.size());
  }
  geom.ok = geom.series != nullptr && geom.width > 0 && geom.height > 0 && geom.depth > 0 &&
            !geom.series->color;
  return geom;
}

std::string paneBaseModality(int pane) {
  const PaneGeom geom = geomForPane(pane);
  if (!geom.series) return {};
  return geom.series->modality;
}

bool paneHasSeries(int pane) {
  const PaneGeom geom = geomForPane(pane);
  return geom.series && !geom.series->slices.empty();
}

// Наложить ПЭТ только на это окно. Остальные окна, которые ещё не были
// сфьюжены, остаются без наложения.
void fusePetOntoPane(int index, int pane) {
  if (index < 0 || index >= static_cast<int>(g_seriesPanel.records.size())) return;
  if (pane < 0 || pane >= g_layout) return;
  if (g_panes[pane].layer == 2) {
    applySeriesToPane(index, pane);
    return;
  }
  // Сначала делаем панель активной: её фьюжн переезжает в g_state, и загрузка
  // нового ПЭТ кладёт его именно в это окно, не задевая соседние фьюжны.
  if (g_activePane != pane) {
    activatePane(pane);
  } else {
    activatePaneSeries(pane);
  }
  const pet::SeriesRecord& record = g_seriesPanel.records[static_cast<std::size_t>(index)];
  std::string error;
  if (!loadFusionSeries(widen(g_seriesPanel.root), error, scanUidForRecord(record.uid), &record.files)) {
    showWarning(g_state.window, error, L"Aegleum: фьюжн");
    return;
  }
  g_panes[pane].layer = -1;
  g_panes[pane].ignoreFusionMap = false;
  g_state.fusionVisible = true;
  g_state.fusionSubtract = false;
  if (g_panes[pane].map == pet::ColourMap::Gray) g_panes[pane].map = pet::ColourMap::HotIron;
  g_state.map = g_panes[pane].map;
  g_seriesPanel.fusion = index;
  g_paneDirty[pane] = true;
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

pet::VolumeGrid gridFromGeom(const PaneGeom& geom) {
  pet::VolumeGrid grid;
  if (!geom.ok || geom.series == nullptr) return grid;
  pet::fillVolumeGeometry(*geom.series, geom.width, geom.height, geom.depth, grid);
  const double measured = measuredSliceSpacing(*geom.series);
  if (measured > 0.001) {
    grid.spacingZ = measured;
  } else if (geom.series->sliceSpacing > 0.001) {
    grid.spacingZ = geom.series->sliceSpacing;
  }
  return grid;
}

int axisSizeOf(int axis, const PaneGeom& geom) {
  if (axis == 0) return geom.width;
  if (axis == 1) return geom.height;
  return geom.depth;
}

bool samePatientSpace(const pet::VolumeGrid& a, const pet::VolumeGrid& b,
                      const pet::DicomSeries& seriesA, const pet::DicomSeries& seriesB) {
  return pet::volumesSharePatientSpace(a, b, seriesA, seriesB);
}

void copyGridGeometry(const pet::VolumeGrid& source, pet::VolumeGrid& target) {
  // В adjustThreshold source — это сам g_threshold.grid: присваивание
  // target = {} обнуляло и источник, и следующий пересчёт порога молча
  // завершался (width == 0). Собираем свежую геометрию отдельно.
  pet::VolumeGrid fresh;
  fresh.width = source.width;
  fresh.height = source.height;
  fresh.depth = source.depth;
  fresh.spacingX = source.spacingX;
  fresh.spacingY = source.spacingY;
  fresh.spacingZ = source.spacingZ;
  for (int i = 0; i < 3; ++i) {
    fresh.origin[i] = source.origin[i];
    fresh.rowDirection[i] = source.rowDirection[i];
    fresh.columnDirection[i] = source.columnDirection[i];
    fresh.normalDirection[i] = source.normalDirection[i];
  }
  target = std::move(fresh);
}

// Дробный индекс вокселя → мм LPS (обратно gridCoords). Нужна для контуров
// сечения и для перевода куба между сеткой ПЭТ и сеткой КТ.
void gridPointMm(const pet::VolumeGrid& grid, const double voxel[3], double out[3]) {
  const double spacing[3] = {grid.spacingX, grid.spacingY, grid.spacingZ};
  const double* directions[3] = {grid.rowDirection, grid.columnDirection,
                                 grid.normalDirection};
  for (int i = 0; i < 3; ++i) {
    out[i] = grid.origin[i];
    for (int axis = 0; axis < 3; ++axis) {
      out[i] += directions[axis][i] * voxel[axis] * spacing[axis];
    }
  }
}

std::size_t thresholdMaskSize(const pet::VoiBox& box) {
  const std::size_t dx = static_cast<std::size_t>(std::abs(box.x1 - box.x0) + 1);
  const std::size_t dy = static_cast<std::size_t>(std::abs(box.y1 - box.y0) + 1);
  const std::size_t dz = static_cast<std::size_t>(std::abs(box.z1 - box.z0) + 1);
  return dx * dy * dz;
}

void gridCoords(const pet::VolumeGrid& grid, const double mm[3], double out[3]) {
  const double d[3] = {mm[0] - grid.origin[0], mm[1] - grid.origin[1],
                       mm[2] - grid.origin[2]};
  for (int axis = 0; axis < 3; ++axis) {
    const double* direction = axis == 0 ? grid.rowDirection
                              : axis == 1 ? grid.columnDirection : grid.normalDirection;
    const double spacing = axis == 0 ? grid.spacingX
                           : axis == 1 ? grid.spacingY : grid.spacingZ;
    out[axis] = (d[0] * direction[0] + d[1] * direction[1] + d[2] * direction[2]) /
                (spacing > 1e-6 ? spacing : 1.0);
  }
}

bool voxelToPlanePixel(const double voxel[3], int viewMode, double& px, double& py,
                       double& fixed) {
  if (viewMode == 0) {
    px = voxel[0];
    py = voxel[1];
    fixed = voxel[2];
    return true;
  }
  if (viewMode >= 1 && viewMode <= 3) {
    const MprAxes axes = mprAxes(viewMode);
    const int outWidth = axisSize(axes.u.axis);
    const int outHeight = axisSize(axes.v.axis);
    px = axes.u.sign < 0 ? outWidth - 1 - voxel[axes.u.axis] : voxel[axes.u.axis];
    py = axes.vFlip ? outHeight - 1 - voxel[axes.v.axis] : voxel[axes.v.axis];
    fixed = voxel[axes.fixedAxis];
    return true;
  }
  return false;
}

bool planePixelToScreen(const RECT& area, const PaneScale& scale, double px, double py,
                        double& sx, double& sy) {
  if (scale.viewWidth <= 0 || scale.viewHeight <= 0) return false;
  const double width = static_cast<double>(std::max<LONG>(area.right - area.left, 1));
  const double height = static_cast<double>(std::max<LONG>(area.bottom - area.top, 1));
  sx = ((px / scale.viewWidth - 0.5) * scale.scaleX + 0.5 + scale.panX) * width;
  sy = ((py / scale.viewHeight - 0.5) * scale.scaleY + 0.5 + scale.panY) * height;
  return true;
}

PaneScale paneScaleOf(int pane, const RECT& area, int viewMode) {
  PaneScale scale;
  const float width = static_cast<float>(std::max<LONG>(area.right - area.left, 1));
  const float height = static_cast<float>(std::max<LONG>(area.bottom - area.top, 1));
  const bool mpr = viewMode >= 1 && viewMode <= 3;
  const PaneGeom paneGeom = geomForPane(pane);
  // t77u: раньше scale.trace никогда не выставлялся → drawImage игнорировал
  // traceView (GPU MIP/VR) и рисовал старый colourView/fusion (чёрный экран
  // или «залипший» 2D-фьюжн при title «MIP GPU»).
  scale.trace = g_state.traceDisplay && g_state.traceTexture &&
                (g_state.mipMode || viewMode == 4 || viewMode == 5 || g_vol3d.visible);
  scale.colourPlane = !scale.trace && g_state.fusionDisplay && g_state.sliceIsColour;
  if (scale.trace && g_state.traceWidth > 0 && g_state.traceHeight > 0) {
    scale.viewWidth = g_state.traceWidth;
    scale.viewHeight = g_state.traceHeight;
  } else if (mpr && g_state.mprDisplayFromSlice && g_state.sliceWidth > 0 && g_state.sliceHeight > 0) {
    scale.viewWidth = g_state.sliceWidth;
    scale.viewHeight = g_state.sliceHeight;
  } else if (mpr) {
    const MprAxes axes = paneGeom.ok ? mprAxes(*paneGeom.series, viewMode) : mprAxes(viewMode);
    scale.viewWidth = paneGeom.ok ? axisSizeOf(axes.u.axis, paneGeom) : axisSize(axes.u.axis);
    scale.viewHeight = paneGeom.ok ? axisSizeOf(axes.v.axis, paneGeom) : axisSize(axes.v.axis);
  } else if (viewMode == 4 || viewMode == 5) {
    scale.viewWidth = g_state.traceWidth;
    scale.viewHeight = g_state.traceHeight;
  } else if (paneGeom.ok) {
    scale.viewWidth = paneGeom.width;
    scale.viewHeight = paneGeom.height;
  } else {
    scale.viewWidth = g_state.sliceWidth;
    scale.viewHeight = g_state.sliceHeight;
  }
  scale.mpr = mpr && !scale.trace && !scale.colourPlane;
  const Pane& paneState = g_panes[std::clamp(pane, 0, kMaxPanes - 1)];
  scale.panX = paneState.panX;
  scale.panY = paneState.panY;
  if (scale.viewWidth > 0 && scale.viewHeight > 0) {
    float imageAspect = static_cast<float>(scale.viewWidth) / scale.viewHeight;
    if (mpr) {
      const MprAxes axes = paneGeom.ok ? mprAxes(*paneGeom.series, viewMode) : mprAxes(viewMode);
      auto spacingOf = [&](int axis) {
        if (!paneGeom.ok || paneGeom.series == nullptr) return axisSpacing(axis);
        const pet::DicomSeries& series = *paneGeom.series;
        if (axis == 0) return series.columnSpacing > 0.001 ? static_cast<float>(series.columnSpacing) : 1.0f;
        if (axis == 1) return series.pixelSpacing > 0.001 ? static_cast<float>(series.pixelSpacing) : 1.0f;
        const double measured = measuredSliceSpacing(series);
        if (measured > 0.001) return static_cast<float>(measured);
        return series.sliceSpacing > 0.001 ? static_cast<float>(series.sliceSpacing) : 1.0f;
      };
      const float physicalWidth = static_cast<float>(scale.viewWidth) * spacingOf(axes.u.axis);
      const float physicalHeight = static_cast<float>(scale.viewHeight) * spacingOf(axes.v.axis);
      if (physicalHeight > 0.0f) imageAspect = physicalWidth / physicalHeight;
    } else if (viewMode == 0 && !scale.trace && paneGeom.series != nullptr) {
      // Исходный стек DICOM/NIfTI сразу показываем в физических пропорциях.
      imageAspect = pet::stackPhysicalAspect(scale.viewWidth, scale.viewHeight, *paneGeom.series);
    }
    if (!scale.trace && (paneState.rotQuarter & 1) != 0 && imageAspect > 1e-4f) {
      imageAspect = 1.0f / imageAspect;
    }
    const float windowAspect = width / height;
    if (imageAspect > windowAspect) scale.scaleY = windowAspect / imageAspect;
    else scale.scaleX = imageAspect / windowAspect;
    scale.scaleX *= paneState.zoom;
    scale.scaleY *= paneState.zoom;
  }
  return scale;
}

// Точка плоскости, которую сейчас показывает панель, и нормаль этой плоскости.
bool panePlaneSample(int pane, double point[3], double normal[3]) {
  const PaneGeom geom = geomForPane(pane);
  if (!geom.ok) return false;
  const pet::VolumeGrid grid = gridFromGeom(geom);
  double voxel[3] = {grid.width * 0.5, grid.height * 0.5, grid.depth * 0.5};
  int fixed = 2;
  const int mode = g_panes[pane].viewMode;
  bool exactPoint = false;
  if (mode == 0) {
    voxel[2] = static_cast<double>(g_panes[pane].sliceIndex);
    fixed = 2;
    if (geom.series && !geom.series->slices.empty()) {
      exactPoint = pet::sliceCenterMm(*geom.series, g_panes[pane].sliceIndex, point);
    }
  } else if (mode >= 1 && mode <= 3) {
    fixed = mprAxes(*geom.series, mode).fixedAxis;
    voxel[fixed] = static_cast<double>(g_panes[pane].mprIndex);
  } else {
    return false;
  }
  if (!exactPoint) gridPointMm(grid, voxel, point);
  const double* direction = fixed == 0 ? grid.rowDirection
                            : fixed == 1 ? grid.columnDirection : grid.normalDirection;
  for (int i = 0; i < 3; ++i) normal[i] = direction[i];
  const double length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
  if (length < 1e-9) return false;
  for (int i = 0; i < 3; ++i) normal[i] /= length;
  return true;
}

void constrainPointToPane(double mm[3], int pane) {
  double plane[3] = {0, 0, 0};
  double normal[3] = {0, 0, 0};
  if (!panePlaneSample(pane, plane, normal)) return;
  const double delta = (plane[0] - mm[0]) * normal[0] + (plane[1] - mm[1]) * normal[1] +
                       (plane[2] - mm[2]) * normal[2];
  for (int i = 0; i < 3; ++i) mm[i] += normal[i] * delta;
}

int canonicalLpsAxisForPlaneClass(int planeClass) {
  if (planeClass == 0) return 2;  // axial -> Z (Superior/Inferior)
  if (planeClass == 1) return 1;  // coronal -> Y (Anterior/Posterior)
  return 0;                       // sagittal -> X (Left/Right)
}

bool captureSyncAnchorForPane(int pane) {
  if (pane < 0 || pane >= kMaxPanes) return false;
  const int pc = panePlaneClass(pane);
  if (pc < 0) return false;
  const PaneGeom geom = geomForPane(pane);
  if (!geom.ok || geom.series == nullptr) return false;
  double mm[3] = {0, 0, 0};
  double normal[3] = {0, 0, 0};
  if (!panePlaneSample(pane, mm, normal)) return false;
  ManualSyncAnchor& a = g_syncAnchors[pane];
  a.valid = true;
  a.seriesUid = geom.series->seriesInstanceUid;
  a.viewMode = g_panes[pane].viewMode;
  a.planeClass = pc;
  a.lpsPosMm = mm[canonicalLpsAxisForPlaneClass(pc)];
  return true;
}

void captureSyncAnchors() {
  if (g_activePane >= 0 && g_activePane < kMaxPanes) storePane(g_activePane);
  clearSyncAnchors();
  for (int i = 0; i < g_layout && i < kMaxPanes; ++i) {
    captureSyncAnchorForPane(i);
  }
}

void syncNewPaneToReference(int targetPane, int refPane) {
  if (g_syncMode == 0 || g_layout <= 1) return;
  if (targetPane < 0 || targetPane >= g_layout || refPane < 0 || refPane >= g_layout ||
      targetPane == refPane) {
    return;
  }
  const int refClass = panePlaneClass(refPane);
  const int newClass = panePlaneClass(targetPane);
  if (refClass < 0 || refClass != newClass) return;
  double refMm[3] = {0, 0, 0}, refNorm[3] = {0, 0, 0};
  const PaneGeom refGeom = geomForPane(refPane);
  const PaneGeom newGeom = geomForPane(targetPane);
  if (!refGeom.ok || !newGeom.ok || !panePlaneSample(refPane, refMm, refNorm)) return;
  const pet::VolumeGrid refGrid = gridFromGeom(refGeom);
  const pet::VolumeGrid newGrid = gridFromGeom(newGeom);
  if (!samePatientSpace(refGrid, newGrid, *refGeom.series, *newGeom.series)) return;
  if (g_panes[targetPane].viewMode == 0 && newGeom.series && !newGeom.series->slices.empty()) {
    const int syncedIdx = pet::closestSliceIndexByPositionMm(*newGeom.series, refMm);
    g_panes[targetPane].sliceIndex = syncedIdx;
    if (g_activePane == targetPane) g_state.sliceIndex = syncedIdx;
    g_paneDirty[targetPane] = true;
  }
}

void syncSlicesFromActive() {
  if (g_syncMode == 0 || g_layout <= 1) return;
  storePane(g_activePane);
  const PaneGeom activeGeom = geomForPane(g_activePane);
  if (!activeGeom.ok) return;
  const pet::VolumeGrid activeGrid = gridFromGeom(activeGeom);
  const int mode = g_panes[g_activePane].viewMode;
  if (mode < 0 || mode > 3) return;
  // Точка синхронизации: при 3D-курсоре — он, иначе центр текущего среза активной
  // панели. Не протягиваем точку через чужие плоскости: из-за этого аксиал
  // «странно» крутил соседний сагиттальный стек.
  double mm[3] = {0, 0, 0};
  double activeNormal[3] = {0, 0, 0};
  if (g_cursor3d.visible) {
    for (int i = 0; i < 3; ++i) mm[i] = g_cursor3d.mm[i];
    constrainPointToPane(mm, g_activePane);
    for (int i = 0; i < 3; ++i) g_cursor3d.mm[i] = mm[i];
    mpr3d::followPatient(mm);
  } else if (!panePlaneSample(g_activePane, mm, activeNormal)) {
    return;
  }
  const int activeClass = panePlaneClass(g_activePane);
  const int lpsAxis = canonicalLpsAxisForPlaneClass(activeClass);
  auto anchorMatches = [&](int pane, const pet::DicomSeries& ser, int pc) {
    const ManualSyncAnchor& a = g_syncAnchors[pane];
    return a.valid && a.seriesUid == ser.seriesInstanceUid &&
           a.viewMode == g_panes[pane].viewMode && a.planeClass == pc;
  };
  for (int i = 0; i < g_layout; ++i) {
    if (i == g_activePane) continue;
    // Листание колесом только для той же плоскости (аксиал↔аксиал и т.д.).
    // Разные плоскости (аксиал и сагиттальный) не двигаем: для них есть 3D-курсор.
    const int targetClass = panePlaneClass(i);
    if (activeClass < 0 || targetClass < 0 || activeClass != targetClass) continue;
    const PaneGeom geom = geomForPane(i);
    if (!geom.ok) continue;
    const pet::VolumeGrid grid = gridFromGeom(geom);
    Pane& target = g_panes[i];
    const bool linked = coregPanesLinked(g_activePane, i);
    const bool sameSpace =
        !linked && samePatientSpace(activeGrid, grid, *activeGeom.series, *geom.series);
    if (!linked && !sameSpace) {
      // Ручная синхронизация (Y) между сериями разных исследований / разных PatientID /
      // разных FrameOfReferenceUID: смещаем целевое окно от его якорной LPS-координаты
      // ровно на физическую дельту активного окна в мм.
      if (!anchorMatches(g_activePane, *activeGeom.series, activeClass)) {
        captureSyncAnchorForPane(g_activePane);
      }
      if (!anchorMatches(i, *geom.series, targetClass)) {
        captureSyncAnchorForPane(i);
      }
      if (!g_syncAnchors[g_activePane].valid || !g_syncAnchors[i].valid) continue;
      const double deltaLpsMm = mm[lpsAxis] - g_syncAnchors[g_activePane].lpsPosMm;
      if (target.viewMode == 0) {
        const int maxIdx = std::max(geom.depth - 1, 0);
        const int index = pet::computeManualSyncSliceIndex(
            grid, 2, lpsAxis, g_syncAnchors[i].lpsPosMm, deltaLpsMm, maxIdx);
        if (index != target.sliceIndex) {
          target.sliceIndex = index;
          g_paneDirty[i] = true;
        }
      } else if (target.viewMode >= 1 && target.viewMode <= 3) {
        const MprAxes axes = mprAxes(*geom.series, target.viewMode);
        const int limit = std::max(axisSizeOf(axes.fixedAxis, geom) - 1, 0);
        const int index = pet::computeManualSyncSliceIndex(
            grid, axes.fixedAxis, lpsAxis, g_syncAnchors[i].lpsPosMm, deltaLpsMm, limit);
        if (index != target.mprIndex) {
          target.mprIndex = index;
          g_paneDirty[i] = true;
        }
      }
      continue;
    }
    double mapped[3] = {mm[0], mm[1], mm[2]};
    if (linked) mapMmThroughCoregLink(g_activePane, i, mapped);
    double coords[3] = {0, 0, 0};
    gridCoords(grid, mapped, coords);
    if (target.viewMode == 0) {
      const int index = (geom.series && !geom.series->slices.empty())
                            ? pet::closestSliceIndexByPositionMm(*geom.series, mapped)
                            : std::clamp(static_cast<int>(std::llround(coords[2])), 0,
                                         std::max(geom.depth - 1, 0));
      if (index != target.sliceIndex) {
        target.sliceIndex = index;
        g_paneDirty[i] = true;
      }
    } else if (target.viewMode >= 1 && target.viewMode <= 3) {
      const MprAxes axes = mprAxes(*geom.series, target.viewMode);
      const int limit = std::max(axisSizeOf(axes.fixedAxis, geom) - 1, 0);
      const int index =
          std::clamp(static_cast<int>(std::llround(coords[axes.fixedAxis])), 0, limit);
      if (index != target.mprIndex) {
        target.mprIndex = index;
        g_paneDirty[i] = true;
      }
    }
  }
}


// Расстояние точки в мм от origin сетки вдоль её оси — то же, что gridCoords,
// но в миллиметрах. В этих координатах живёт рамка VOI.
double axisMmOfPoint(const pet::VolumeGrid& grid, const double mm[3], int axis) {
  const double d[3] = {mm[0] - grid.origin[0], mm[1] - grid.origin[1],
                       mm[2] - grid.origin[2]};
  const double* direction = axis == 0 ? grid.rowDirection
                            : axis == 1 ? grid.columnDirection : grid.normalDirection;
  return d[0] * direction[0] + d[1] * direction[1] + d[2] * direction[2];
}

// Рамка в мм → индексы сетки слоя и обратно. Индексы округляются только для
// маски и статистики; рисунок берёт мм, поэтому рамка гладко следует за мышью.
void syncThresholdGeometry() {
  pet::VolumeGrid& grid = g_threshold.grid;
  if (grid.width <= 0 || grid.height <= 0 || grid.depth <= 0) return;
  const double spacing[3] = {grid.spacingX, grid.spacingY, grid.spacingZ};
  const int dims[3] = {grid.width, grid.height, grid.depth};
  int lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
  for (int axis = 0; axis < 3; ++axis) {
    const double limit = std::max((dims[axis] - 1) * spacing[axis], 0.0);
    double a = std::clamp(std::min(g_threshold.loAxis[axis], g_threshold.hiAxis[axis]),
                          0.0, limit);
    double b = std::clamp(std::max(g_threshold.loAxis[axis], g_threshold.hiAxis[axis]),
                          0.0, limit);
    if (b - a < 2.0) {
      if (a + 2.0 <= limit) b = a + 2.0;
      else a = std::max(0.0, b - 2.0);
    }
    g_threshold.loAxis[axis] = a;
    g_threshold.hiAxis[axis] = b;
    lo[axis] = std::clamp(static_cast<int>(std::llround(a / spacing[axis])), 0, dims[axis] - 1);
    hi[axis] = std::clamp(static_cast<int>(std::llround(b / spacing[axis])), 0, dims[axis] - 1);
    if (hi[axis] <= lo[axis]) {
      if (lo[axis] + 1 < dims[axis]) hi[axis] = lo[axis] + 1;
      else if (lo[axis] > 0) lo[axis] -= 1;
    }
  }
  g_threshold.box = pet::VoiBox{lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]};
  double loVoxel[3] = {static_cast<double>(lo[0]), static_cast<double>(lo[1]),
                       static_cast<double>(lo[2])};
  double hiVoxel[3] = {static_cast<double>(hi[0]), static_cast<double>(hi[1]),
                       static_cast<double>(hi[2])};
  double mmLo[3] = {0, 0, 0}, mmHi[3] = {0, 0, 0};
  gridPointMm(grid, loVoxel, mmLo);
  gridPointMm(grid, hiVoxel, mmHi);
  for (int axis = 0; axis < 3; ++axis) {
    g_threshold.centreMm[axis] = (mmLo[axis] + mmHi[axis]) * 0.5;
    // Размер — по мм-рамке, а не по округлённым индексам: иначе перенос куба
    // менял бы его размер на воксель.
    g_threshold.sizeMm[axis] =
        std::max(g_threshold.hiAxis[axis] - g_threshold.loAxis[axis], spacing[axis]);
  }
}

// Порог считается в 3D внутри рамки. Режим: процент от максимума в рамке или
// абсолютный SUV (bw/lbm) — клиницисту привычнее порог «SUV ≥ 2.0».
bool rebuildThresholdVoi(const pet::VoiBox& box, const pet::VolumeGrid& geometry,
                         bool usePet, const std::int16_t* voxels, std::size_t count,
                         std::wstring& text, pet::ValueHistogram* outHistogram,
                         std::wstring* outTitle, bool withContours, const int* seedIjk) {
  const int width = geometry.width;
  const int height = geometry.height;
  const int depth = geometry.depth;
  if (!voxels || width <= 0 || height <= 0 || depth <= 0) return false;
  const std::size_t total = static_cast<std::size_t>(width) * height * depth;
  // Ровно та сетка, по которой собрана геометрия: раньше проверялось «не
  // меньше», и объём другой серии с тем же числом вокселей молча читался как
  // этот — цифры были чужими. Для ПЭТ-МРТ это реально: у МР и ПЭТ разные
  // матрицы, но одинаковое произведение бывает.
  if (count != total) {
    crumb("threshold: buffer does not match geometry");
    return false;
  }
  const int x0 = std::clamp(std::min(box.x0, box.x1), 0, width - 1);
  const int x1 = std::clamp(std::max(box.x0, box.x1), 0, width - 1);
  const int y0 = std::clamp(std::min(box.y0, box.y1), 0, height - 1);
  const int y1 = std::clamp(std::max(box.y0, box.y1), 0, height - 1);
  const int z0 = std::clamp(std::min(box.z0, box.z1), 0, depth - 1);
  const int z1 = std::clamp(std::max(box.z0, box.z1), 0, depth - 1);
  double maximum = -1e30;
  for (int z = z0; z <= z1; ++z) {
    for (int y = y0; y <= y1; ++y) {
      for (int x = x0; x <= x1; ++x) {
        const std::size_t at = (static_cast<std::size_t>(z) * height + y) * width + x;
        if (at < count) maximum = std::max(maximum, static_cast<double>(voxels[at]));
      }
    }
  }
  if (maximum <= 0.0) return false;
  int mode = g_threshold.mode;
  double factor = 1.0;
  if (mode != 0) {
    const pet::SuvCalibration& calibration =
        mode == 2 && g_state.suvLbm.available ? g_state.suvLbm : g_state.suv;
    if (!usePet || !calibration.available || calibration.factor <= 0.0) {
      mode = 0;                     // SUV без ПЭТ-калибровки не посчитать
      g_threshold.mode = 0;
    } else {
      factor = calibration.factor;
    }
  }
  const double threshold = mode == 0 ? maximum * g_threshold.percent / 100.0
                                     : g_threshold.absoluteSuv / factor;
  if (threshold <= 0.0) return false;
  const double spacing[3] = {geometry.spacingX, geometry.spacingY, geometry.spacingZ};
  pet::VoiMaskResult mask;
  try {
    const pet::VoiComponent component =
        seedIjk != nullptr ? pet::VoiComponent::Seed : pet::VoiComponent::Largest;
    mask = pet::thresholdVoi(voxels, count, width, height, depth, spacing, box, threshold,
                             pet::VoiConnectivity::Six, component, seedIjk);
  } catch (const std::bad_alloc&) {
    // Куб на всё тело раньше ронял приложение прямо в протяжке ручки:
    // нехватка памяти — не повод падать во время просмотра.
    crumb("threshold: out of memory for mask");
    return false;
  }
  if (!mask.valid) {
    crumb("threshold: mask empty");
    return false;
  }

  g_threshold.valid = true;
  g_threshold.threshold = threshold;
  g_threshold.voxels = mask.voxels;
  g_threshold.mean = mask.mean;
  g_threshold.max = mask.max;
  g_threshold.hasMax = mask.hasMax;
  if (mask.hasMax) {
    g_threshold.maxIjk[0] = mask.maxX;
    g_threshold.maxIjk[1] = mask.maxY;
    g_threshold.maxIjk[2] = mask.maxZ;
    double voxel[3] = {static_cast<double>(mask.maxX), static_cast<double>(mask.maxY),
                       static_cast<double>(mask.maxZ)};
    gridPointMm(geometry, voxel, g_threshold.maxMm);
  } else {
    g_threshold.maxIjk[0] = g_threshold.maxIjk[1] = g_threshold.maxIjk[2] = 0;
    g_threshold.maxMm[0] = g_threshold.maxMm[1] = g_threshold.maxMm[2] = 0.0;
  }
  g_threshold.volumeCm3 = mask.volumeMm3 / 1000.0;
  g_threshold.box = pet::VoiBox{x0, y0, z0, x1, y1, z1};
  // Рамка в мм задаётся по той же рамке индексов: иначе после правки из
  // панели (а не кликом) в состоянии осталась бы старая мм-рамка и рисунок
  // разошёлся бы с маской.
  for (int axis = 0; axis < 3; ++axis) {
    const int a = axis == 0 ? x0 : (axis == 1 ? y0 : z0);
    const int b = axis == 0 ? x1 : (axis == 1 ? y1 : z1);
    g_threshold.loAxis[axis] = std::min(a, b) * spacing[axis];
    g_threshold.hiAxis[axis] = std::max(a, b) * spacing[axis];
  }
  g_threshold.usePet = usePet;
  g_threshold.boxVolumeCm3 =
      static_cast<double>(x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1) * spacing[0] *
      spacing[1] * spacing[2] / 1000.0;
  {
    pet::VolumeGrid fresh;
    copyGridGeometry(geometry, fresh);
    g_threshold.grid = std::move(fresh);
  }
  syncThresholdGeometry();
  // Маску строим ровно по той рамке, которую потом рисуем: syncThresholdGeometry
  // мог округлить индексы, и старая рамка давала несовпадение размеров.
  const pet::VoiBox cube = g_threshold.box;
  const int lo[3] = {std::min(cube.x0, cube.x1), std::min(cube.y0, cube.y1),
                     std::min(cube.z0, cube.z1)};
  const int hi[3] = {std::max(cube.x0, cube.x1), std::max(cube.y0, cube.y1),
                     std::max(cube.z0, cube.z1)};
  const int dx = hi[0] - lo[0] + 1, dy = hi[1] - lo[1] + 1, dz = hi[2] - lo[2] + 1;
  // thresholdVoi теперь отдаёт маску только по кубу: копировать её из полного
  // объёма не нужно, а на 512x512x400 это экономило сотни мегабайт на кадр.
  g_threshold.mask = mask.mask;
  if (withContours) {
    for (int axis = 0; axis < 3; ++axis) g_threshold.contours[axis] = pet::voiContour(mask, axis);
  }

  // Цифры подписаны в текущей шкале (SUVbw/SUVlbm/сырые) независимо от
  // того, чем задан порог — процентом или абсолютным SUV. Раньше в режиме
  // «% от максимума» статистика оставалась сырой, и создавалось ощущение,
  // что переключатель U не влияет на измерения.
  // Статистика порогового VOI идёт в той шкале, которой задан порог.
  // Нижние кнопки SUVbw/SUVlbm меняют режим порога, а не g_state.suvMode,
  // поэтому раньше цифры оставались в SUVbw и почти не отличались.
  const pet::SuvCalibration& statsSuv =
      mode == 2 && g_state.suvLbm.available ? g_state.suvLbm
      : mode == 1 && g_state.suv.available ? g_state.suv
      : displaySuv();
  const bool suv = usePet && statsSuv.available && statsSuv.factor > 0.0;
  // NIfTI-серия как основа: значения лежат в int16-шкале, показываем в
  // исходных единицах карты (rescaleSlope / rescaleIntercept).
  const bool niftiUnits = !usePet && !suv && g_state.series.modality == "NIfTI" &&
                          (g_state.series.rescaleSlope != 1.0 ||
                           g_state.series.rescaleIntercept != 0.0);
  const auto shownValue = [&](double stored) {
    if (suv) return stored * statsSuv.factor;
    if (niftiUnits) {
      return stored * g_state.series.rescaleSlope + g_state.series.rescaleIntercept;
    }
    return stored;
  };
  if (outHistogram) {
    std::vector<double> values;
    values.reserve(mask.voxels);
    for (std::size_t at = 0; at < mask.mask.size(); ++at) {
      if (!mask.mask[at]) continue;
      const int lz = static_cast<int>(at / (static_cast<std::size_t>(dx) * dy));
      const int ly = static_cast<int>((at / static_cast<std::size_t>(dx)) % dy);
      const int lx = static_cast<int>(at % static_cast<std::size_t>(dx));
      const std::size_t global =
          (static_cast<std::size_t>(lo[2] + lz) * height + (lo[1] + ly)) * width +
          (lo[0] + lx);
      if (global < total) values.push_back(static_cast<double>(voxels[global]));
    }
    const pet::MeasurementStats stats = pet::collectValues(values, mask.volumeMm3);
    const pet::MeasurementStats shown =
        niftiUnits ? niftiValueUnits(stats) : (suv ? pet::toSuv(stats, statsSuv) : stats);
    *outHistogram = shown.histogram;
    if (outTitle) {
      *outTitle = suv ? L"VOI \u00b7 " + widen(pet::suvNormalizationName(
                                                 statsSuv.normalization))
                      : L"VOI \u00b7 \u0437\u043d\u0430\u0447\u0435\u043d\u0438\u044f";
    }
  }

  const double shownFactor = suv ? statsSuv.factor : 1.0;
  const std::wstring units = suv ? widen(pet::suvNormalizationName(statsSuv.normalization))
                                 : std::wstring(L"\u0441\u044b\u0440\u044b\u0435");
  std::wstring head;
  if (mode == 0) {
    head = L"порог " + std::to_wstring(g_threshold.percent) + L"%";
    if (usePet && (g_state.suv.available || g_state.suvLbm.available)) head += L" · B: SUV";
  } else {
    const pet::SuvCalibration& calibration = mode == 2 ? g_state.suvLbm : g_state.suv;
    head = widen(pet::suvNormalizationName(calibration.normalization)) + L" \u2265 " +
           fmtNumber(g_threshold.absoluteSuv, 2) + L" · B: %";
  }
  std::wstring peakText;
  // SUVpeak на drag порогового VOI жег UI-поток на больших объёмах.
  // Считаем только при полной пересборке (withContours=true).
  if (withContours && usePet && (g_state.suv.available || g_state.suvLbm.available)) {
    const double radius = std::max({g_threshold.sizeMm[0], g_threshold.sizeMm[1],
                                    g_threshold.sizeMm[2], 6.2}) *
                          0.5;
    const pet::SuvPeak peak =
        pet::suvPeakSphere(geometry, voxels, count, g_threshold.centreMm, radius);
    if (peak.valid) {
      peakText = L" \u00b7 \u043f\u0438\u043a " + fmtNumber(peak.peak * shownFactor, 2);
      g_state.suvPeak = peak.peak * shownFactor;
    }
  }
  text = head + L" \u00b7 " + units + L" \u00b7 ср " + fmtNumber(shownValue(mask.mean), 2) +
         L" \u00b7 макс " +
         fmtNumber(shownValue(mask.max), 2) + peakText + L" \u00b7 V " +
         fmtNumber(mask.volumeMm3 / 1000.0, 1) + L" см\u00b3";
  if (g_threshold.hasMax) text += L" · J→max";
  return true;
}

// Один вход для смены шкалы: и клавиша U, и чипы на кадре, и меню измерений
// должны менять цифры у всех измерений, а не только у порогового VOI.
void setSuvMode(int mode) {
  mode = std::clamp(mode, 0, 2);
  if (mode != kSuvRaw) {
    const pet::SuvCalibration& calibration = mode == kSuvLbm ? g_state.suvLbm : g_state.suv;
    if (!calibration.available) return;
  }
  g_state.suvMode = mode;
  refreshAllAnnotationTexts();
  if (g_threshold.valid && g_threshold.usePet) {
    if (g_threshold.mode != mode) {
      setThresholdMode(mode);
    } else {
      adjustThreshold(0);
    }
  }
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

void setThresholdMode(int mode) {
  mode = std::clamp(mode, 0, 2);
  if (mode != 0) {
    const pet::SuvCalibration& calibration = mode == 2 ? g_state.suvLbm : g_state.suv;
    if (!calibration.available) return;
    if (g_threshold.valid && !g_threshold.usePet) return;
  }
  if (!g_threshold.valid) {
    g_threshold.mode = mode;
    return;
  }
  if (g_threshold.mode == mode) return;
  g_threshold.mode = mode;
  if (mode != 0) {
    const pet::SuvCalibration& calibration = mode == 2 ? g_state.suvLbm : g_state.suv;
    const double factor = calibration.factor > 0.0 ? calibration.factor : 1.0;
    const double half = 0.5 * g_threshold.max * factor;
    g_threshold.absoluteSuv = std::clamp(std::round(half * 10.0) / 10.0, 0.1, 50.0);
  }
  adjustThreshold(0);
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

void adjustThreshold(int deltaPercent) {
  if (!g_threshold.valid || g_threshold.grid.width <= 0) return;
  if (g_threshold.mode == 0) {
    const int percent = std::clamp(g_threshold.percent + deltaPercent, 5, 95);
    if (percent == g_threshold.percent) return;
    g_threshold.percent = percent;
  } else {
    const double step = deltaPercent > 0 ? 0.25 : -0.25;
    const double next = std::clamp(g_threshold.absoluteSuv + step, 0.1, 50.0);
    if (std::fabs(next - g_threshold.absoluteSuv) < 1e-9) return;
    g_threshold.absoluteSuv = next;
  }
  crumb("threshold: adjust");
  const bool usePet = g_threshold.usePet;
  const ThresholdVoxels source = thresholdSourceVoxels(g_threshold);
  if (!source.data) {
    crumb("threshold adjust: source volume not found");
    g_state.sliceDirty = true;
    return;
  }
  std::wstring text;
  pet::ValueHistogram histogram;
  std::wstring title;
  if (rebuildThresholdVoi(g_threshold.box, g_threshold.grid, usePet, source.data, source.count,
                          text, &histogram, &title)) {
    updateThresholdAnnotation(text, histogram, title);
  } else {
    for (auto it = g_annotations.rbegin(); it != g_annotations.rend(); ++it) {
      if (it->tool != kToolThresholdVoi) continue;
      if (it->thresholdId != 0 && g_threshold.id != 0 && it->thresholdId != g_threshold.id) continue;
      it->text = g_threshold.mode == 0
          ? L"порог: пусто"
          : L"[" + widen(pet::suvNormalizationName(
                (g_threshold.mode == 2 ? g_state.suvLbm : g_state.suv).normalization)) +
                L" \u2265 " + fmtNumber(g_threshold.absoluteSuv, 2) + L"] пусто";
      break;
    }
  }
  g_state.sliceDirty = true;
}

// B: процент → SUVbw → SUVlbm → процент. Недоступные шкалы пропускаем.
void jumpThresholdToMax() {
  if (!g_threshold.valid || !g_threshold.hasMax) return;
  const double* mm = g_threshold.maxMm;
  for (int i = 0; i < 3; ++i) g_cursor3d.mm[i] = mm[i];
  g_cursor3d.visible = true;
  g_cursor3d.sourcePane = g_activePane;
  const pet::VolumeGrid baseGrid = g_threshold.usePet ? g_state.fusionVolume : ctGeometry();
  for (int i = 0; i < g_layout && i < kMaxPanes; ++i) {
    Pane& target = g_panes[i];
    const PaneGeom geom = geomForPane(i);
    if (!geom.ok) continue;
    if (baseGrid.width > 0 && !samePatientSpace(baseGrid, gridFromGeom(geom),
            g_threshold.usePet ? g_state.fusionSeries : g_state.series, *geom.series)) {
      continue;
    }
    double voxel[3] = {0, 0, 0};
    gridCoords(gridFromGeom(geom), mm, voxel);
    if (target.viewMode >= 1 && target.viewMode <= 3) {
      const MprAxes axes = mprAxes(*geom.series, target.viewMode);
      const int limit = std::max(axisSizeOf(axes.fixedAxis, geom) - 1, 0);
      target.mprIndex = std::clamp(static_cast<int>(std::llround(voxel[axes.fixedAxis])), 0, limit);
    } else if (target.viewMode == 0) {
      target.sliceIndex = std::clamp(static_cast<int>(std::llround(voxel[2])), 0,
                                    std::max(geom.depth - 1, 0));
    }
    g_paneDirty[i] = true;
  }
  if (g_activePane >= 0 && g_activePane < kMaxPanes) {
    g_state.sliceIndex = g_panes[g_activePane].sliceIndex;
    g_state.mprIndex = g_panes[g_activePane].mprIndex;
  }
  g_allPanesDirty = true;
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  mpr3d::followPatient(g_cursor3d.mm);
}

void cycleThresholdMode() {
  if (!g_threshold.valid) return;
  int next = g_threshold.mode;
  for (int step = 0; step < 3; ++step) {
    next = (next + 1) % 3;
    if (next == 0) break;
    const pet::SuvCalibration& calibration = next == 2 ? g_state.suvLbm : g_state.suv;
    if (g_threshold.usePet && calibration.available) break;
  }
  g_threshold.mode = next;
  if (next != 0) {
    // 2.0 SUV по умолчанию могла оказаться выше всего очага и дать пустоту.
    // Начинаем с половины максимума в кубе — видно, что порог работает.
    const pet::SuvCalibration& calibration = next == 2 ? g_state.suvLbm : g_state.suv;
    const double factor = calibration.factor > 0.0 ? calibration.factor : 1.0;
    const double half = 0.5 * g_threshold.max * factor;
    g_threshold.absoluteSuv = std::clamp(std::round(half * 10.0) / 10.0, 0.1, 50.0);
  }
  adjustThreshold(0);
  if (next != 0) {
    const bool usePet = g_threshold.usePet;
    const ThresholdVoxels source = thresholdSourceVoxels(g_threshold);
    if (source.data) {
      std::wstring text;
      pet::ValueHistogram histogram;
      std::wstring title;
      if (rebuildThresholdVoi(g_threshold.box, g_threshold.grid, usePet, source.data,
                              source.count, text, &histogram, &title)) {
        updateThresholdAnnotation(text, histogram, title);
      }
    }
  }
  g_state.sliceDirty = true;
}

// Подпись, гистограмма и геометрия единственного порогового VOI.
void updateThresholdAnnotation(const std::wstring& text,
                               const pet::ValueHistogram& histogram,
                               const std::wstring& title) {
  for (auto it = g_annotations.rbegin(); it != g_annotations.rend(); ++it) {
    if (it->tool != kToolThresholdVoi) continue;
    if (it->thresholdId != 0 && g_threshold.id != 0 && it->thresholdId != g_threshold.id) continue;
    it->text = text;
    it->histogram = histogram;
    it->histogramTitle = title;
    it->hasVolume = true;
    it->rect = true;
    for (int axis = 0; axis < 3; ++axis) {
      it->centreMm[axis] = g_threshold.centreMm[axis];
      it->sizeMm[axis] = g_threshold.sizeMm[axis];
    }
    return;
  }
}

// Один клик инструментом «пороговый VOI» ставит куб ~1.7 см³ (12 мм ребро)
// в точку под курсором и сразу применяет внутри него 3D-порог. Инструмент
// после этого снимается: следующий клик листает срезы, а не ставит второй куб.
// Пиксель панели → мм пациента. В отличие от imageToMm не зависит от
// глобального «активного» режима: панелей теперь до девяти, и у каждой свой вид.
bool paneImageToMm(const PlaneView& view, double px, double py, double out[3]) {
  const PaneGeom paneGeom = geomForPane(view.pane);
  const pet::VolumeGrid ct = paneGeom.ok ? gridFromGeom(paneGeom) : ctGeometry();
  if (ct.width <= 0 || ct.height <= 0 || ct.depth <= 0) return false;
  double voxel[3] = {ct.width * 0.5, ct.height * 0.5, ct.depth * 0.5};
  if (view.viewMode >= 1 && view.viewMode <= 3) {
    const MprAxes axes = paneGeom.ok ? mprAxes(*paneGeom.series, view.viewMode)
                                     : mprAxes(view.viewMode);
    const int outWidth = paneGeom.ok ? std::max(axisSizeOf(axes.u.axis, paneGeom), 1)
                                     : axisSize(axes.u.axis);
    const int outHeight = paneGeom.ok ? std::max(axisSizeOf(axes.v.axis, paneGeom), 1)
                                      : axisSize(axes.v.axis);
    voxel[axes.fixedAxis] = static_cast<double>(view.index);
    voxel[axes.u.axis] = axes.u.sign < 0 ? outWidth - 1 - px : px;
    voxel[axes.v.axis] = axes.vFlip ? outHeight - 1 - py : py;
  } else if (view.viewMode == 0) {
    voxel[0] = px;
    voxel[1] = py;
    voxel[2] = static_cast<double>(view.index);
  } else {
    return false;
  }
  gridPointMm(ct, voxel, out);
  return true;
}

void selectAnnotation(int index);

bool placeThresholdCube(int pane, int x, int y) {
  RECT client{};
  GetClientRect(g_state.window, &client);
  const PlaneView view = planeViewOf(pane, client.right - client.left,
                                    client.bottom - client.top);
  if (view.viewMode < 0 || view.viewMode > 3) return false;
  double px = 0, py = 0;
  if (!screenToImage(pane, x - view.area.left, y - view.area.top, view.scale, px, py)) {
    return false;
  }
  double mm[3] = {0, 0, 0};
  if (!paneImageToMm(view, px, py, mm)) return false;
  // t87u: сначала проверяем, работаем ли по ПЭТ-слою. На T1+ПЭТ фьюжне
  // g_state.fusionVolume уже в памяти — вызов ensureVolume() раньше синхронно
  // декодировал 200-500 срезов Т1 с диска и грузил 300+ МБ 3D-текстуру на GPU.
  const bool usePet = petLayerActive();
  if (!usePet && (!ensureCpuVolume() || g_state.volumeVoxels.empty())) {
    g_state.error = "пороговый VOI: нет объёма (дождитесь загрузки серии)";
    return false;
  }
  const pet::VolumeGrid ct = usePet ? pet::VolumeGrid{} : ctGeometry();
  const pet::VolumeGrid& grid = usePet ? g_state.fusionVolume : ct;
  const std::int16_t* voxels = usePet ? g_state.fusionVolume.voxels.data()
                                      : g_state.volumeVoxels.data();
  const std::size_t count = usePet ? g_state.fusionVolume.voxels.size()
                                   : g_state.volumeVoxels.size();
  if (!voxels || count == 0 || grid.width <= 0 || grid.height <= 0 || grid.depth <= 0) {
    g_state.error = "пороговый VOI: нет вокселей для порога";
    return false;
  }
  const int mode = g_threshold.mode;
  const int percent = g_threshold.percent;
  const double absolute = g_threshold.absoluteSuv;
  ThresholdState created;
  created.mode = mode;
  created.percent = percent;
  created.absoluteSuv = absolute;
  created.id = g_thresholdNextId++;
  g_thresholdBank.push_back(std::move(created));
  g_thresholdActive = static_cast<int>(g_thresholdBank.size()) - 1;
  g_threshold.sourceUid =
      usePet ? g_state.fusionSeries.seriesInstanceUid : g_state.series.seriesInstanceUid;
  {
    pet::VolumeGrid fresh;
    copyGridGeometry(grid, fresh);
    g_threshold.grid = std::move(fresh);
  }
  const double spacing[3] = {grid.spacingX, grid.spacingY, grid.spacingZ};
  const int dims[3] = {grid.width, grid.height, grid.depth};
  // Чуть больший стартовый куб: на ПЭТ с крупным вокселем ±6 мм иногда
  // попадал в «пустой» край очага и постановка молча срывалась.
  constexpr double kHalfMm = 10.0;
  for (int axis = 0; axis < 3; ++axis) {
    const double limit = (dims[axis] - 1) * spacing[axis];
    const double centre = axisMmOfPoint(grid, mm, axis);
    g_threshold.loAxis[axis] = std::clamp(centre - kHalfMm, 0.0, limit);
    g_threshold.hiAxis[axis] = std::clamp(centre + kHalfMm, 0.0, limit);
  }
  syncThresholdGeometry();
  int seedIjk[3] = {0, 0, 0};
  {
    double gi[3] = {0, 0, 0};
    gridCoords(grid, mm, gi);
    seedIjk[0] = std::clamp(static_cast<int>(std::lround(gi[0])), 0, dims[0] - 1);
    seedIjk[1] = std::clamp(static_cast<int>(std::lround(gi[1])), 0, dims[1] - 1);
    seedIjk[2] = std::clamp(static_cast<int>(std::lround(gi[2])), 0, dims[2] - 1);
  }
  std::wstring text;
  pet::ValueHistogram histogram;
  std::wstring title;
  if (!rebuildThresholdVoi(g_threshold.box, g_threshold.grid, usePet, voxels, count, text,
                           &histogram, &title, true, seedIjk)) {
    g_threshold.valid = false;
    // Убираем пустую запись банка — иначе «периодически не ставится» копило
    // мёртвые VOI и мешало следующим кликам.
    if (!g_thresholdBank.empty() && g_thresholdActive == static_cast<int>(g_thresholdBank.size()) - 1) {
      g_thresholdBank.pop_back();
      g_thresholdActive = g_thresholdBank.empty() ? -1 : static_cast<int>(g_thresholdBank.size()) - 1;
    }
    g_state.error = "пороговый VOI: в точке клика нет сигнала выше порога";
    return false;
  }
  Annotation annotation;
  annotation.pane = pane;
  annotation.tool = kToolThresholdVoi;
  annotation.thresholdId = g_threshold.id;
  annotation.hasVolume = true;
  annotation.rect = true;
  annotation.x0 = annotation.x1 = x - view.area.left;
  annotation.y0 = annotation.y1 = y - view.area.top;
  annotation.sliceMode = view.viewMode;
  annotation.sliceIndex = view.index;
  annotation.text = text;
  annotation.histogram = histogram;
  annotation.histogramTitle = title;
  for (int axis = 0; axis < 3; ++axis) {
    annotation.centreMm[axis] = g_threshold.centreMm[axis];
    annotation.sizeMm[axis] = g_threshold.sizeMm[axis];
  }
  g_annotations.push_back(annotation);
  selectAnnotation(static_cast<int>(g_annotations.size()) - 1);
  g_tool = kToolNone;
  g_toolDragging = false;
  return true;
}

bool startThresholdHandleOne(int pane, int x, int y, bool handlesOnly, bool interiorOnly) {
  if (!g_threshold.valid) return false;
  RECT client{};
  GetClientRect(g_state.window, &client);
  const PlaneView view = planeViewOf(pane, client.right - client.left,
                                    client.bottom - client.top);
  ThresholdFrame frame;
  if (!buildThresholdFrame(view, frame)) return false;
  int hit = -1;
  double best = 8.0;
  for (std::size_t i = 0; i < frame.handles.size(); ++i) {
    POINT point{};
    if (!thresholdPointScreen(view, frame.handles[i], point)) continue;
    const double distance = std::hypot(static_cast<double>(x - point.x),
                                       static_cast<double>(y - point.y));
    if (distance <= best) {
      best = distance;
      hit = static_cast<int>(i);
    }
  }
  double px = 0, py = 0;
  if (!screenToImage(pane, x - view.area.left, y - view.area.top, view.scale, px, py)) {
    return false;
  }
  bool moving = false;
  if (hit < 0) {
    if (handlesOnly) return false;
    if (!frame.contains(px, py)) return false;
    moving = true;
  } else if (interiorOnly) {
    return false;
  }
  double cursorMm[3] = {0, 0, 0};
  if (!paneImageToMm(view, px, py, cursorMm)) return false;
  g_handle = ThresholdHandleDrag{};
  g_handle.active = true;
  g_handle.move = moving;
  g_handle.pane = pane;
  g_handle.handle = hit;
  g_handle.thresholdId = g_threshold.id;
  g_handle.uAxis = frame.uAxis;
  g_handle.vAxis = frame.vAxis;
  if (hit >= 0 && hit < static_cast<int>(frame.handles.size())) {
    const ThresholdHandlePoint& point = frame.handles[static_cast<std::size_t>(hit)];
    g_handle.uLow = point.uLow;
    g_handle.uHigh = point.uHigh;
    g_handle.vLow = point.vLow;
    g_handle.vHigh = point.vHigh;
  }
  g_handle.usePet = g_threshold.usePet;
  copyGridGeometry(g_threshold.grid, g_handle.grid);
  for (int axis = 0; axis < 3; ++axis) {
    g_handle.loAxis[axis] = g_threshold.loAxis[axis];
    g_handle.hiAxis[axis] = g_threshold.hiAxis[axis];
    g_handle.startAxis[axis] = axisMmOfPoint(g_handle.grid, cursorMm, axis);
  }
  return true;
}

bool startThresholdHandle(int pane, int x, int y) {
  if (g_thresholdBank.empty()) return startThresholdHandleOne(pane, x, y, false, false);
  const int saved = g_thresholdActive;
  RECT client{};
  GetClientRect(g_state.window, &client);
  const PlaneView view = planeViewOf(pane, client.right - client.left,
                                    client.bottom - client.top);
  double px = 0, py = 0;
  if (!screenToImage(pane, x - view.area.left, y - view.area.top, view.scale, px, py)) {
    return false;
  }

  // Ручки всех VOI: берём ближайшую в радиусе 8 px — иначе при наложении
  // кубов «самый новый» перехватывал чужой угол.
  int bestHandleIndex = -1;
  int bestHandle = -1;
  double bestHandleDist = 8.0;
  for (int i = 0; i < static_cast<int>(g_thresholdBank.size()); ++i) {
    if (!g_thresholdBank[static_cast<std::size_t>(i)].valid) continue;
    g_thresholdActive = i;
    ThresholdFrame frame;
    if (!buildThresholdFrame(view, frame)) continue;
    for (std::size_t h = 0; h < frame.handles.size(); ++h) {
      POINT point{};
      if (!thresholdPointScreen(view, frame.handles[h], point)) continue;
      const double distance = std::hypot(static_cast<double>(x - point.x),
                                         static_cast<double>(y - point.y));
      if (distance <= bestHandleDist) {
        bestHandleDist = distance;
        bestHandleIndex = i;
        bestHandle = static_cast<int>(h);
      }
    }
  }
  if (bestHandleIndex >= 0) {
    g_thresholdActive = bestHandleIndex;
    if (startThresholdHandleOne(pane, x, y, true, false)) return true;
  }

  // Внутри куба: при пересечении берём VOI, чей центр сечения ближе к
  // клику. Раньше newest-first: VOI сзади перехватывал перенос переднего.
  int bestInterior = -1;
  double bestScore = 1e300;
  for (int i = 0; i < static_cast<int>(g_thresholdBank.size()); ++i) {
    if (!g_thresholdBank[static_cast<std::size_t>(i)].valid) continue;
    g_thresholdActive = i;
    ThresholdFrame frame;
    if (!buildThresholdFrame(view, frame) || frame.hull.empty()) continue;
    if (!frame.contains(px, py)) continue;
    double cx = 0, cy = 0;
    for (const ThresholdHandlePoint& p : frame.hull) {
      cx += p.px;
      cy += p.py;
    }
    cx /= static_cast<double>(frame.hull.size());
    cy /= static_cast<double>(frame.hull.size());
    const double score = (px - cx) * (px - cx) + (py - cy) * (py - cy);
    if (score < bestScore) {
      bestScore = score;
      bestInterior = i;
    }
  }
  if (bestInterior >= 0) {
    g_thresholdActive = bestInterior;
    if (startThresholdHandleOne(pane, x, y, false, true)) return true;
  }

  g_thresholdActive = saved;
  return false;
}

void dragThresholdHandle(int x, int y) {
  if (!g_handle.active) return;
  // Панель могли убрать из раскладки или заменить серию прямо во время
  // протяжки: ручку в таком случае бросаем, а не считаем по чужой сетке.
  if (g_handle.pane < 0 || g_handle.pane >= g_layout) {
    g_handle = ThresholdHandleDrag{};
    crumb("threshold drag: pane left layout");
    return;
  }
  // Paint временно перебирает g_thresholdActive — возвращаем VOI, который
  // схватили на mouse-down, иначе перенос уезжает на чужой куб.
  if (g_handle.thresholdId != 0) activateThresholdId(g_handle.thresholdId);
  crumb("threshold drag: move");
  RECT client{};
  GetClientRect(g_state.window, &client);
  const PlaneView view = planeViewOf(g_handle.pane, client.right - client.left,
                                    client.bottom - client.top);
  double px = 0, py = 0;
  if (!screenToImage(g_handle.pane, x - view.area.left, y - view.area.top, view.scale, px,
                     py)) return;
  double cursorMm[3] = {0, 0, 0};
  if (!paneImageToMm(view, px, py, cursorMm)) return;
  const double spacing[3] = {g_handle.grid.spacingX, g_handle.grid.spacingY,
                             g_handle.grid.spacingZ};
  const int dims[3] = {g_handle.grid.width, g_handle.grid.height, g_handle.grid.depth};
  double cursor[3] = {0, 0, 0};
  for (int axis = 0; axis < 3; ++axis) {
    cursor[axis] = axisMmOfPoint(g_handle.grid, cursorMm, axis);
  }
  double lo[3] = {g_handle.loAxis[0], g_handle.loAxis[1], g_handle.loAxis[2]};
  double hi[3] = {g_handle.hiAxis[0], g_handle.hiAxis[1], g_handle.hiAxis[2]};
  const auto limit = [&](int axis) {
    return std::max((dims[axis] - 1) * spacing[axis], 0.0);
  };
  if (g_handle.move) {
    for (int axis = 0; axis < 3; ++axis) {
      const double delta = cursor[axis] - g_handle.startAxis[axis];
      const double shift = std::clamp(delta, -lo[axis], limit(axis) - hi[axis]);
      lo[axis] += shift;
      hi[axis] += shift;
    }
  } else {
    const int uAxis = g_handle.uAxis;
    const int vAxis = g_handle.vAxis;
    const double minimum = 2.0;
    if (g_handle.uLow) {
      lo[uAxis] = std::clamp(cursor[uAxis], 0.0, hi[uAxis] - minimum);
    }
    if (g_handle.uHigh) {
      hi[uAxis] = std::clamp(cursor[uAxis], lo[uAxis] + minimum, limit(uAxis));
    }
    if (g_handle.vLow) {
      lo[vAxis] = std::clamp(cursor[vAxis], 0.0, hi[vAxis] - minimum);
    }
    if (g_handle.vHigh) {
      hi[vAxis] = std::clamp(cursor[vAxis], lo[vAxis] + minimum, limit(vAxis));
    }
  }
  for (int axis = 0; axis < 3; ++axis) {
    g_threshold.loAxis[axis] = lo[axis];
    g_threshold.hiAxis[axis] = hi[axis];
  }
  // Рамку для ручек берём из lo/hiAxis (buildThresholdFrame). box и mask
  // трогаем только вместе с успешной пересборкой — иначе при увеличении
  // куба contour/fill читают старую маску новым box и падают.
  for (auto it = g_annotations.rbegin(); it != g_annotations.rend(); ++it) {
    if (it->tool != kToolThresholdVoi) continue;
    if (it->thresholdId != 0 && g_threshold.id != 0 && it->thresholdId != g_threshold.id) continue;
    for (int axis = 0; axis < 3; ++axis) {
      it->centreMm[axis] = (lo[axis] + hi[axis]) * 0.5;
      it->sizeMm[axis] = std::max(hi[axis] - lo[axis], 1e-3);
    }
    break;
  }
  // Пересчёт маски на протяжке — редко и без контуров проекций. Заливка
  // на drag отключена, так что частый BFS только жег UI-поток.
  const ULONGLONG now = GetTickCount64();
  if (g_handle.lastRefresh == 0 || now - g_handle.lastRefresh >= 80) {
    g_handle.lastRefresh = now;
    const pet::VoiBox previousBox = g_threshold.box;
    syncThresholdGeometry();
    const bool usePet = g_threshold.usePet;
    const ThresholdVoxels source = thresholdSourceVoxels(g_threshold);
    std::wstring text;
    pet::ValueHistogram histogram;
    std::wstring title;
    if (source.data &&
        rebuildThresholdVoi(g_threshold.box, g_threshold.grid, usePet, source.data,
                            source.count, text, &histogram, &title, false)) {
      updateThresholdAnnotation(text, histogram, title);
    } else {
      // Маска не пересчиталась — возвращаем box к прежнему, совпадающему с mask.
      g_threshold.box = previousBox;
      for (auto it = g_annotations.rbegin(); it != g_annotations.rend(); ++it) {
        if (it->tool != kToolThresholdVoi) continue;
        if (it->thresholdId != 0 && g_threshold.id != 0 && it->thresholdId != g_threshold.id) continue;
        it->text = L"порог: ждём…";
        break;
      }
    }
  }
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

void finishThresholdHandle() {
  if (!g_handle.active) return;
  crumb("threshold drag: finish");
  if (g_handle.thresholdId != 0) activateThresholdId(g_handle.thresholdId);
  g_handle.active = false;
  // Доводим box до lo/hiAxis, которые тянули мышкой, затем полная маска+контуры.
  syncThresholdGeometry();
  const bool usePet = g_threshold.usePet;
  const ThresholdVoxels source = thresholdSourceVoxels(g_threshold);
  if (!source.data) {
    // Источник не нашли (панель закрыли/сменили серию): куб не убиваем,
    // иначе VOI пропадал бы насовсем из-за одного неудачного протягивания.
    crumb("threshold finish: source volume not found");
    for (auto it = g_annotations.rbegin(); it != g_annotations.rend(); ++it) {
      if (it->tool == kToolThresholdVoi &&
          (it->thresholdId == 0 || g_threshold.id == 0 || it->thresholdId == g_threshold.id)) {
        it->text = L"порог: нет данных";
        break;
      }
    }
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    return;
  }
  std::wstring text;
  pet::ValueHistogram histogram;
  std::wstring title;
  if (!rebuildThresholdVoi(g_threshold.box, g_threshold.grid, usePet, source.data, source.count,
                           text, &histogram, &title)) {
    g_threshold.valid = false;
    for (auto it = g_annotations.rbegin(); it != g_annotations.rend(); ++it) {
      if (it->tool == kToolThresholdVoi &&
          (it->thresholdId == 0 || g_threshold.id == 0 || it->thresholdId == g_threshold.id)) {
        it->text = L"порог: пусто";
        break;
      }
    }
  } else {
    updateThresholdAnnotation(text, histogram, title);
  }
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}


// Попадание в ручку угла куба на панели под курсором.


bool imageToMmExact(double px, double py, double out[3]);

// t78u: физический размер пикселя 3D-проекции (мм/пиксель) — совпадает с buildTraceParams.
double tracePixelSizeMm() {
  const pet::DicomSeries& series = g_state.series;
  const double sx = series.columnSpacing > 0.0 ? series.columnSpacing : 1.0;
  const double sy = series.pixelSpacing > 0.0 ? series.pixelSpacing : 1.0;
  const double sz = sliceSpacingMm();
  const double sizeX = std::max(g_state.volumeWidth, 1) * sx;
  const double sizeY = std::max(g_state.volumeHeight, 1) * sy;
  const double sizeZ = std::max(g_state.volumeDepth, 1) * sz;
  const double radius = 0.5 * std::sqrt(sizeX * sizeX + sizeY * sizeY + sizeZ * sizeZ);
  const double zoom = g_state.mipZoom > 0.05 ? g_state.mipZoom : 1.0;
  const int dim = std::max({g_state.traceWidth, g_state.traceHeight, 1});
  return (2.0 * radius) / (static_cast<double>(dim) * zoom);
}

// t78u: выборка MIP-лучей внутри 3D ROI (эллипс/прямоугольник) для статистики и SUV.
bool sampleTraceRoiStats(double px0, double py0, double px1, double py1, bool isRect,
                         pet::MeasurementStats& out) {
  out = pet::MeasurementStats{};
  if (g_state.volumeVoxels.empty() || g_state.volumeWidth <= 0 ||
      g_state.volumeHeight <= 0 || g_state.volumeDepth <= 0) {
    return false;
  }
  const int tw = std::max(g_state.traceWidth, 1);
  const int th = std::max(g_state.traceHeight, 1);
  pet_shader::TraceVolume vol;
  vol.width = g_state.volumeWidth;
  vol.height = g_state.volumeHeight;
  vol.depth = g_state.volumeDepth;
  vol.spacingX = g_state.series.columnSpacing > 0.0 ? g_state.series.columnSpacing : 1.0;
  vol.spacingY = g_state.series.pixelSpacing > 0.0 ? g_state.series.pixelSpacing : 1.0;
  vol.spacingZ = sliceSpacingMm();
  for (int i = 0; i < 3; ++i) {
    vol.rowDirection[i] = g_state.series.rowDirection[i];
    vol.columnDirection[i] = g_state.series.columnDirection[i];
    vol.normalDirection[i] = g_state.series.normalDirection[i];
  }
  pet_shader::TraceView view;
  view.yawDegrees = g_state.mipYaw;
  view.pitchDegrees = g_state.mipPitch;
  view.zoom = g_state.mipZoom;
  view.width = tw;
  view.height = th;
  view.windowWidth = g_state.windowWidth;
  view.windowLevel = g_state.windowLevel;
  pet_shader::TraceParams p{};
  if (!pet_shader::buildTraceParams(vol, view, p)) return false;

  const double left = std::clamp(std::min(px0, px1), 0.0, static_cast<double>(tw - 1));
  const double right = std::clamp(std::max(px0, px1), 0.0, static_cast<double>(tw - 1));
  const double top = std::clamp(std::min(py0, py1), 0.0, static_cast<double>(th - 1));
  const double bottom = std::clamp(std::max(py0, py1), 0.0, static_cast<double>(th - 1));
  const double cx = (left + right) * 0.5;
  const double cy = (top + bottom) * 0.5;
  const double rx = std::max((right - left) * 0.5, 0.5);
  const double ry = std::max((bottom - top) * 0.5, 0.5);
  const int stepPx = std::max(1, static_cast<int>(std::ceil(std::max(right - left, bottom - top) / 48.0)));
  const int steps = std::max(1, static_cast<int>(p.dims[3]));
  const int rayStep = std::max(1, steps / 160);
  const int vw = vol.width, vh = vol.height, vd = vol.depth;
  const std::int16_t* vox = g_state.volumeVoxels.data();

  std::vector<double> vals;
  vals.reserve(2500);
  for (int y = static_cast<int>(std::floor(top)); y <= static_cast<int>(std::ceil(bottom)); y += stepPx) {
    for (int x = static_cast<int>(std::floor(left)); x <= static_cast<int>(std::ceil(right)); x += stepPx) {
      if (!isRect) {
        const double dx = (x - cx) / rx;
        const double dy = (y - cy) / ry;
        if (dx * dx + dy * dy > 1.0) continue;
      }
      const double ox = p.origin[0] + p.rightStep[0] * x + p.upStep[0] * y;
      const double oy = p.origin[1] + p.rightStep[1] * x + p.upStep[1] * y;
      const double oz = p.origin[2] + p.rightStep[2] * x + p.upStep[2] * y;
      double best = -1e30;
      bool hit = false;
      for (int s = 0; s <= steps; s += rayStep) {
        const int ix = static_cast<int>(std::lround(ox + p.forwardStep[0] * s));
        const int iy = static_cast<int>(std::lround(oy + p.forwardStep[1] * s));
        const int iz = static_cast<int>(std::lround(oz + p.forwardStep[2] * s));
        if (ix < 0 || iy < 0 || iz < 0 || ix >= vw || iy >= vh || iz >= vd) continue;
        const std::size_t idx = (static_cast<std::size_t>(iz) * vh + iy) * vw + ix;
        const double v = static_cast<double>(vox[idx]);
        if (!hit || v > best) { best = v; hit = true; }
      }
      if (hit) vals.push_back(best);
    }
  }
  if (vals.empty()) return false;
  double sum = 0.0, mn = vals[0], mx = vals[0];
  for (double v : vals) {
    sum += v;
    if (v < mn) mn = v;
    if (v > mx) mx = v;
  }
  const double mean = sum / vals.size();
  double var = 0.0;
  for (double v : vals) var += (v - mean) * (v - mean);
  const double mm = tracePixelSizeMm();
  const double areaPx = isRect ? ((right - left) * (bottom - top))
                               : (3.14159265358979323846 * rx * ry);
  out.valid = true;
  out.count = static_cast<int>(vals.size());
  out.mean = mean;
  out.min = mn;
  out.max = mx;
  out.sd = std::sqrt(var / vals.size());
  out.extent = std::max(areaPx * mm * mm, 0.0);
  return true;
}

void finishAnnotation(Annotation& annotation) {
  annotation.sliceMode = g_state.viewMode;
  annotation.sliceIndex = g_state.viewMode == 0 ? g_state.sliceIndex : g_state.mprIndex;
  // t91u: пересчёт после переноса/правки не должен снимать выделение,
  // иначе Delete после перетаскивания стирал все измерения панели.
  annotation.histogram = pet::ValueHistogram{};
  annotation.histogramTitle.clear();
  RECT client{};
  GetClientRect(g_state.window, &client);
  const RECT area = paneRect(annotation.pane, client.right - client.left,
                             client.bottom - client.top);
  const PaneScale scale =
      g_state.viewMode == 0 && annotation.pane >= 0 && annotation.pane < kMaxPanes
          ? paneScaleOf(annotation.pane, area, 0)
          : paneScaleFor(area);
  double px0 = 0, py0 = 0, px1 = 0, py1 = 0;
  if (!screenToImage(annotation.pane, annotation.x0, annotation.y0, scale, px0, py0) ||
      !screenToImage(annotation.pane, annotation.x1, annotation.y1, scale, px1, py1) ||
      scale.viewWidth <= 0 || scale.viewHeight <= 0) {
    annotation.text = L"нет кадра";
    return;
  }
  // Запоминаем пиксели среза: при следующей перерисовке (в т.ч. после зума
  // или сдвига панели) фигура пересчитывается из них, а не из экранных
  // координат момента создания.
  if (annotation.tool == kToolRuler || annotation.tool == kToolRoi ||
      annotation.tool == kToolArrow) {
    annotation.hasPlane = true;
    annotation.planeX0 = px0;
    annotation.planeY0 = py0;
    annotation.planeX1 = px1;
    annotation.planeY1 = py1;
  }
  if (annotation.tool == kToolArrow) {
    annotation.text.clear();
    return;
  }
  if (annotation.tool == kToolPencil || annotation.tool == kToolAngle ||
      annotation.tool == kToolArea) {
    annotation.planePoints.clear();
    annotation.planePoints.reserve(annotation.screenPoints.size());
    for (const pet::Point2D& pt : annotation.screenPoints) {
      double ix = 0.0, iy = 0.0;
      if (screenToImage(annotation.pane, pt.x, pt.y, scale, ix, iy)) {
        annotation.planePoints.push_back({ix, iy});
      }
    }
    annotation.hasPlane = !annotation.planePoints.empty();
    if (!annotation.planePoints.empty()) {
      double minX = annotation.planePoints[0].x, maxX = minX;
      double minY = annotation.planePoints[0].y, maxY = minY;
      for (const pet::Point2D& pt : annotation.planePoints) {
        minX = std::min(minX, pt.x); maxX = std::max(maxX, pt.x);
        minY = std::min(minY, pt.y); maxY = std::max(maxY, pt.y);
      }
      annotation.planeX0 = minX; annotation.planeY0 = minY;
      annotation.planeX1 = maxX; annotation.planeY1 = maxY;
    }
    if (annotation.tool == kToolPencil) {
      annotation.text.clear();
      return;
    }
    const PlaneData plane = currentPlane();
    const double spacingX = plane.valid ? plane.spacingX : 1.0;
    const double spacingY = plane.valid ? plane.spacingY : 1.0;
    if (annotation.tool == kToolAngle) {
      if (annotation.planePoints.size() >= 3) {
        const double deg = pet::angleDegrees(annotation.planePoints[0],
                                             annotation.planePoints[1],
                                             annotation.planePoints[2],
                                             spacingX, spacingY);
        annotation.text = fmtNumber(deg, 1) + L"°";
      } else {
        annotation.text.clear();
      }
      return;
    }
    if (annotation.tool == kToolArea) {
      if (annotation.planePoints.size() < 3) {
        annotation.text = L"пусто";
        return;
      }
      const double areaMm2 = pet::polygonAreaMm2(annotation.planePoints, spacingX, spacingY);
      const std::wstring areaStr = areaMm2 >= 100.0
          ? (fmtNumber(areaMm2 / 100.0, 2) + L" см²")
          : (fmtNumber(areaMm2, 1) + L" мм²");
      if (plane.valid) {
        if (petLayerActive()) {
          pet::MeasurementStats petStats;
          if (roiPolygonPet(plane, annotation.planePoints, petStats)) {
            annotation.stats = petStats;
            annotation.statsKind = 1;
            annotation.statsExtent = 1;
            annotation.text = measurementText(annotation);
            if (suvShown()) {
              annotation.histogram = pet::toSuv(petStats, displaySuv()).histogram;
              annotation.histogramTitle =
                  std::wstring(L"ROI · ПЭТ ") +
                  widen(pet::suvNormalizationName(displaySuv().normalization));
            } else {
              annotation.histogram = petStats.histogram;
              annotation.histogramTitle = L"ROI · ПЭТ значения";
            }
            return;
          }
        }
        const pet::MeasurementStats stats = pet::roiPolygon(
            plane.pixels.data(), plane.pixels.size(), plane.width, plane.height,
            annotation.planePoints, spacingX, spacingY);
        if (stats.valid) {
          const pet::MeasurementStats shown = niftiValueUnits(stats);
          annotation.stats = shown;
          annotation.statsKind = 2;
          annotation.statsExtent = 1;
          annotation.histogram = shown.histogram;
          annotation.histogramTitle = L"Площадь · значения";
          const std::wstring unit = g_state.series.modality == "CT" ? L" HU" : L"";
          annotation.text = areaStr + L" · " + fmtNumber(shown.mean, 1) + L" ± " +
                            fmtNumber(shown.sd, 1) + unit;
          return;
        }
      }
      annotation.text = areaStr;
      return;
    }
  }
  // t78u: измерения в 3D-виде (MIP / ПЭТ инверсия / 3D VR) по шагу 3D-камеры.
  if (g_vol3d.visible || g_state.mipMode || g_state.viewMode == 4 || g_state.viewMode == 5) {
    const double mm = tracePixelSizeMm();
    if (annotation.tool == kToolRuler) {
      annotation.text = fmtNumber(pet::distanceMm(px1 - px0, py1 - py0, mm, mm)) + L" мм";
      return;
    }
    if (annotation.tool == kToolRoi) {
      pet::MeasurementStats stats;
      if (sampleTraceRoiStats(px0, py0, px1, py1, annotation.rect, stats) && stats.valid) {
        if (g_state.series.modality == "PT" && g_state.suv.available) {
          const pet::MeasurementStats suv = pet::toSuv(stats, displaySuv());
          annotation.stats = stats;
          annotation.statsKind = 1;
          annotation.statsExtent = 1;
          annotation.text = L"3D " + widen(pet::suvNormalizationName(displaySuv().normalization)) +
                            L" ср " + fmtNumber(suv.mean, 2) + L" · макс " +
                            fmtNumber(suv.max, 2) + L" · " + fmtNumber(stats.extent, 0) + L" мм²";
        } else {
          annotation.stats = stats;
          annotation.statsKind = 2;
          annotation.statsExtent = 1;
          annotation.text = L"3D ср " + fmtNumber(stats.mean, 0) + L" · макс " +
                            fmtNumber(stats.max, 0) + L" · " + fmtNumber(stats.extent, 0) + L" мм²";
        }
        return;
      }
      annotation.text = L"3D пусто";
      return;
    }
  }
  const PlaneData plane = currentPlane();
  const double spacingX = plane.valid ? plane.spacingX : 1.0;
  const double spacingY = plane.valid ? plane.spacingY : 1.0;
  if (annotation.tool == kToolRuler) {
    annotation.text = fmtNumber(pet::distanceMm(px1 - px0, py1 - py0, spacingX, spacingY)) +
                      L" мм";
    return;
  }
  if (annotation.tool == kToolRoi && plane.valid) {
    const double cx = (px0 + px1) * 0.5;
    const double cy = (py0 + py1) * 0.5;
    const double rx = std::max(std::fabs(px1 - px0) * 0.5, 0.5);
    const double ry = std::max(std::fabs(py1 - py0) * 0.5, 0.5);
    if (annotation.rect) {
      // Прямоугольник: площадь честная (в отличие от эллипса, вписанного в
      // ту же рамку), поэтому средние по органу и по очагу не смешиваются.
      const double left = std::min(px0, px1);
      const double right = std::max(px0, px1);
      const double top = std::min(py0, py1);
      const double bottom = std::max(py0, py1);
      if (petLayerActive()) {
        pet::MeasurementStats petStats;
        if (roiRectanglePet(plane, left, top, right, bottom, petStats)) {
          annotation.stats = petStats;
          annotation.statsKind = 1;
          annotation.statsExtent = 1;
          annotation.text = measurementText(annotation);
          if (suvShown()) {
            annotation.histogram = pet::toSuv(petStats, displaySuv()).histogram;
            annotation.histogramTitle =
                std::wstring(L"ROI · ПЭТ ") +
                widen(pet::suvNormalizationName(displaySuv().normalization));
          } else {
            annotation.histogram = petStats.histogram;
            annotation.histogramTitle = L"ROI · ПЭТ значения";
          }
          return;
        }
      }
      const pet::MeasurementStats stats =
          pet::roiRectangle(plane.pixels.data(), plane.pixels.size(), plane.width, plane.height,
                            left, top, right, bottom, spacingX, spacingY);
      if (!stats.valid) {
        annotation.text = L"пусто";
        return;
      }
      if (g_state.series.modality == "PT" && suvShown()) {
        annotation.stats = stats;
        annotation.statsKind = 1;
        annotation.statsExtent = 1;
        annotation.text = measurementText(annotation);
        annotation.histogram = pet::toSuv(stats, displaySuv()).histogram;
        annotation.histogramTitle =
            std::wstring(L"ROI · ПЭТ ") +
            widen(pet::suvNormalizationName(displaySuv().normalization));
        return;
      }
      const pet::MeasurementStats shownStats = niftiValueUnits(stats);
      annotation.stats = shownStats;
      annotation.statsKind = 2;
      annotation.statsExtent = 1;
      annotation.text = L"ср " + fmtNumber(shownStats.mean) + L" · макс " +
                        fmtNumber(shownStats.max, 0) + L" · SD " + fmtNumber(shownStats.sd) +
                        L" · " + fmtNumber(shownStats.extent, 0) + L" мм²";
      annotation.histogram = shownStats.histogram;
      annotation.histogramTitle = L"ROI · значения";
      return;
    }
    if (petLayerActive()) {
      pet::MeasurementStats petStats;
      if (roiEllipsePet(plane, cx, cy, rx, ry, petStats)) {
        annotation.stats = petStats;
        annotation.statsKind = 1;
        annotation.statsExtent = 1;
        annotation.text = measurementText(annotation);
        if (suvShown()) {
          annotation.histogram = pet::toSuv(petStats, displaySuv()).histogram;
          annotation.histogramTitle =
              std::wstring(L"ROI · ПЭТ ") +
              widen(pet::suvNormalizationName(displaySuv().normalization));
        } else {
          annotation.histogram = petStats.histogram;
          annotation.histogramTitle = L"ROI · ПЭТ значения";
        }
        return;
      }
    }
    const pet::MeasurementStats stats = pet::roiEllipse(
        plane.pixels.data(), plane.pixels.size(), plane.width, plane.height,
        cx, cy, rx, ry, spacingX, spacingY);
    if (!stats.valid) {
      annotation.text = L"пусто";
      return;
    }
    if (g_state.series.modality == "PT" && suvShown()) {
      annotation.stats = stats;
      annotation.statsKind = 1;
      annotation.statsExtent = 1;
      annotation.text = measurementText(annotation);
      annotation.histogram = pet::toSuv(stats, displaySuv()).histogram;
      annotation.histogramTitle =
          std::wstring(L"ROI · ПЭТ ") +
          widen(pet::suvNormalizationName(displaySuv().normalization));
      return;
    }
    const pet::MeasurementStats shownStats = niftiValueUnits(stats);
    annotation.stats = shownStats;
    annotation.statsKind = 2;
    annotation.statsExtent = 1;
    annotation.text = L"ср " + fmtNumber(shownStats.mean) + L" · макс " +
                      fmtNumber(shownStats.max, 0) + L" · SD " + fmtNumber(shownStats.sd) +
                      L" · " + fmtNumber(shownStats.extent, 0) + L" мм²";
    annotation.histogram = shownStats.histogram;
    annotation.histogramTitle = L"ROI · значения";
    return;
  }
  if (annotation.tool == kToolRoi) {
    annotation.text = L"ROI только на 2D";
    return;
  }
  if (annotation.tool == kToolVoi) {
    // t90u: как у порогового VOI — на фьюжне ПЭТ-объём уже в памяти, а
    // ensureVolume() синхронно декодировал всю серию основы и грузил её на GPU.
    const bool sphericalPet = petLayerActive();
    if (!sphericalPet && (!ensureCpuVolume() || g_state.volumeVoxels.empty())) {
      annotation.text = L"нет объёма";
      return;
    }
    double centreMm[3] = {0, 0, 0};
    if (!imageToMmExact((px0 + px1) * 0.5, (py0 + py1) * 0.5, centreMm)) {
      annotation.text = L"нет геометрии";
      return;
    }
    const double radiusMm = std::clamp(
        pet::distanceMm(px1 - px0, py1 - py0, spacingX, spacingY) * 0.5, 3.0, 150.0);
    // Коробка: третье измерение берём равным меньшей стороне рамки — так
    // протяжка мышью задаёт куб, а не бесконечный столб через весь объём.
    double sizeMm[3] = {2.0 * radiusMm, 2.0 * radiusMm, 2.0 * radiusMm};
    if (annotation.rect) {
      double corner0[3] = {0, 0, 0};
      double corner1[3] = {0, 0, 0};
      if (imageToMmExact(std::min(px0, px1), std::min(py0, py1), corner0) &&
          imageToMmExact(std::max(px0, px1), std::max(py0, py1), corner1)) {
        double smallest = 1e9;
        for (int axis = 0; axis < 3; ++axis) {
          sizeMm[axis] = std::fabs(corner1[axis] - corner0[axis]);
          if (sizeMm[axis] > 1e-6) smallest = std::min(smallest, sizeMm[axis]);
        }
        for (int axis = 0; axis < 3; ++axis) {
          // Ось, вдоль которой плоскость не меняется (нормаль среза), получает
          // глубину по меньшей стороне рамки.
          if (sizeMm[axis] <= 1e-6) sizeMm[axis] = smallest < 1e8 ? smallest : radiusMm;
          sizeMm[axis] = std::clamp(sizeMm[axis], 3.0, 300.0);
        }
      }
    }
    const pet::VolumeGrid ct = ctGeometry();
    const bool usePet = sphericalPet;
    const pet::VolumeGrid& grid = usePet ? g_state.fusionVolume : ct;
    const std::int16_t* voxels = usePet ? g_state.fusionVolume.voxels.data()
                                        : g_state.volumeVoxels.data();
    const std::size_t count = usePet ? g_state.fusionVolume.voxels.size()
                                     : g_state.volumeVoxels.size();
    annotation.hasVolume = true;
    for (int axis = 0; axis < 3; ++axis) annotation.centreMm[axis] = centreMm[axis];
    for (int axis = 0; axis < 3; ++axis) annotation.sizeMm[axis] = sizeMm[axis];
    const pet::MeasurementStats stats =
        annotation.rect ? pet::voiBox(grid, voxels, count, centreMm, sizeMm)
                        : pet::voiSphere(grid, voxels, count, centreMm, radiusMm);
    if (!stats.valid) {
      annotation.text = L"пусто";
      return;
    }
    if (usePet && suvShown()) {
      const pet::MeasurementStats suv = pet::toSuv(stats, displaySuv());
      const pet::SuvPeak peak = pet::suvPeakSphere(grid, voxels, count, centreMm, radiusMm);
      g_state.suvPeak = peak.valid ? peak.peak * displaySuv().factor : 0.0;
      annotation.peakRaw = peak.valid ? peak.peak : 0.0;
      annotation.stats = stats;
      annotation.statsKind = 1;
      annotation.statsExtent = 2;
      annotation.text = widen(pet::suvNormalizationName(displaySuv().normalization)) + L" ср " +
                        fmtNumber(suv.mean, 2) + L" · макс " +
                        fmtNumber(suv.max, 2) + L" · пик " + fmtNumber(g_state.suvPeak, 2) +
                        L" · V " + fmtNumber(stats.extent / 1000.0, 1) + L" см³";
      annotation.histogram = suv.histogram;
      annotation.histogramTitle =
          std::wstring(L"VOI · ПЭТ ") + widen(pet::suvNormalizationName(displaySuv().normalization));
      return;
    }
    const pet::MeasurementStats shownStats = usePet ? stats : niftiValueUnits(stats);
    annotation.stats = shownStats;
    annotation.statsKind = usePet ? 1 : 2;
    annotation.statsExtent = 2;
    annotation.text = (usePet ? L"ПЭТ " : L"") + std::wstring(L"ср ") +
                      fmtNumber(shownStats.mean) + L" · макс " + fmtNumber(shownStats.max, 0) +
                      L" · SD " + fmtNumber(shownStats.sd) + L" · V " +
                      fmtNumber(shownStats.extent / 1000.0, 1) + L" см³";
    annotation.histogram = shownStats.histogram;
    annotation.histogramTitle = usePet ? L"VOI · ПЭТ значения" : L"VOI · значения";
  }
  if (annotation.tool == kToolThresholdVoi) {
    const bool usePet = petLayerActive();
    if (!usePet && (!ensureCpuVolume() || g_state.volumeVoxels.empty())) {
      annotation.text = L"нет объёма";
      return;
    }
    const pet::VolumeGrid ct = ctGeometry();
    const pet::VolumeGrid& grid = usePet ? g_state.fusionVolume : ct;
    const std::int16_t* voxels = usePet ? g_state.fusionVolume.voxels.data()
                                        : g_state.volumeVoxels.data();
    const std::size_t count = usePet ? g_state.fusionVolume.voxels.size()
                                     : g_state.volumeVoxels.size();
    g_threshold.sourceUid =
        usePet ? g_state.fusionSeries.seriesInstanceUid : g_state.series.seriesInstanceUid;
    double corner0[3] = {0, 0, 0};
    double corner1[3] = {0, 0, 0};
    if (!imageToMm(std::min(px0, px1), std::min(py0, py1), corner0) ||
        !imageToMm(std::max(px0, px1), std::max(py0, py1), corner1)) {
      annotation.text = L"нет геометрии";
      return;
    }
    double v0[3] = {0, 0, 0};
    double v1[3] = {0, 0, 0};
    gridCoords(grid, corner0, v0);
    gridCoords(grid, corner1, v1);
    const int dimensions[3] = {grid.width, grid.height, grid.depth};
    const int ctFixed = g_state.viewMode >= 1 && g_state.viewMode <= 3
                            ? mprAxes(g_state.viewMode).fixedAxis : 2;
    // Ось сетки слоя, а не индекс оси КТ: у ПЭТ и МРТ direction cosines
    // могут не совпадать, и «глубина» куба уезжала в сагиттальную ось.
    const int fixedAxis = gridAxisFor(grid, ct, ctFixed);
    int lower[3], upper[3];
    for (int axis = 0; axis < 3; ++axis) {
      lower[axis] = static_cast<int>(std::floor(std::min(v0[axis], v1[axis])));
      upper[axis] = static_cast<int>(std::ceil(std::max(v0[axis], v1[axis])));
      if (axis == fixedAxis) { lower[axis] = 0; upper[axis] = dimensions[axis] - 1; }
      lower[axis] = std::clamp(lower[axis], 0, dimensions[axis] - 1);
      upper[axis] = std::clamp(upper[axis], 0, dimensions[axis] - 1);
      if (upper[axis] - lower[axis] < 1 && axis != fixedAxis) upper[axis] = lower[axis] + 1;
    }
    const pet::VoiBox box{lower[0], lower[1], lower[2], upper[0], upper[1], upper[2]};
    annotation.hasVolume = true;
    for (int axis = 0; axis < 3; ++axis) {
      annotation.centreMm[axis] = (corner0[axis] + corner1[axis]) * 0.5;
      annotation.sizeMm[axis] = std::fabs(corner1[axis] - corner0[axis]);
    }
    // Рамка задана в плоскости, но порог трёхмерный: по нормали показываем
    // весь объём, чтобы контур был виден и на соседних срезах.
    annotation.sizeMm[fixedAxis] = dimensions[fixedAxis] *
        (fixedAxis == 0 ? grid.spacingX : fixedAxis == 1 ? grid.spacingY : grid.spacingZ);
    std::wstring text;
    if (!rebuildThresholdVoi(box, grid, usePet, voxels, count, text,
                             &annotation.histogram, &annotation.histogramTitle)) {
      annotation.text = L"порог: пусто";
      return;
    }
    annotation.rect = true;   // коробчатая рамка, а не сфера
    annotation.text = text;
    for (int axis = 0; axis < 3; ++axis) {
      annotation.centreMm[axis] = g_threshold.centreMm[axis];
      annotation.sizeMm[axis] = g_threshold.sizeMm[axis];
    }
  }
}

// 2D-измерение видно только на том срезе и в той плоскости, где его поставили:
// иначе при листании цифры остаются, а понять, к какому кадру они относятся,
// невозможно. VOI привязан к анатомии и виден везде.
bool annotationVisibleOnPlane(const Annotation& annotation, const PlaneView& view) {
  if (annotation.hasVolume) return true;
  if (annotation.sliceMode < 0) return true;
  if ((annotation.sliceMode == 4 || annotation.sliceMode == 5) &&
      (view.viewMode == 4 || view.viewMode == 5)) {
    return true;
  }
  return view.viewMode == annotation.sliceMode && view.index == annotation.sliceIndex;
}

// Экранные координаты 2D-измерения относительно панели. Готовые линейка и ROI
// живут в пикселях среза (planeX0..): при зуме и сдвиге панели фигура растёт
// вместе с картинкой, а не остаётся в координатах момента создания. Черновик
// и VOI остаются в сохранённых экранных x0..y1.
void annotationPaneRect(const Annotation& annotation, const PlaneView& view, double& x0,
                        double& y0, double& x1, double& y1) {
  x0 = annotation.x0;
  y0 = annotation.y0;
  x1 = annotation.x1;
  y1 = annotation.y1;
  if (annotation.hasVolume || !annotation.hasPlane) return;
  if (view.viewMode != annotation.sliceMode) return;
  double sx0 = 0.0, sy0 = 0.0, sx1 = 0.0, sy1 = 0.0;
  if (planePixelToScreen(view.area, view.scale, annotation.planeX0, annotation.planeY0, sx0, sy0) &&
      planePixelToScreen(view.area, view.scale, annotation.planeX1, annotation.planeY1, sx1, sy1)) {
    x0 = sx0;
    y0 = sy0;
    x1 = sx1;
    y1 = sy1;
  }
}

// Выбор, перенос и удаление измерений: клик по линии/ROI/VOI выделяет его,
// протяжка переносит, Delete убирает только выбранное. Раньше стереть можно
// было лишь все измерения панели сразу.
int g_selectedAnnotation = -1;

struct AnnotationEdit {
  bool active = false;
  bool moved = false;
  bool resize = false;     // тянем размер, а не центр
  int resizeHandle = -1;   // 0..7 углы/середины, -1 — свободный радиус
  int pane = -1;
  int index = -1;
  int startX = 0, startY = 0;
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  double startMm[3] = {0, 0, 0};
  double centreMm[3] = {0, 0, 0};
  double sizeMm[3] = {0, 0, 0};
  double startRadius = 0;  // радиус/полуось на старте протяжки
};
AnnotationEdit g_annotationEdit;
bool g_cursorDragging = false;

// Новое исследование открывается с чистого листа: старые раскладка, pan/zoom,
// 3D-курсор, карта инструмента и выбранное измерение не должны переезжать на
// него — иначе поверх новой серии висит чужой фьюжн.
void resetViewForNewStudy() {
  clearPaneSeries();
  mapClear();
  g_selectedAnnotation = -1;
  g_cursor3d = Cursor3d{};
  g_cursorDragging = false;
  for (int i = 0; i < kMaxPanes; ++i) {
    g_panes[i] = Pane{};
    g_paneDirty[i] = true;
  }
  g_activePane = 0;
  g_layout = 1;
  g_layoutRows = 1;
  g_layoutCols = 1;
  g_state.panX = 0.0f;
  g_state.panY = 0.0f;
  g_state.imageZoom = 1.0f;
  g_state.map = pet::ColourMap::Gray;
  g_state.histogramVisible = false;
  g_allPanesDirty = true;
}

// Замена серии внутри уже открытого исследования: раскладка и ориентации окон
// сохраняются, но срезы ставятся на середину новой серии.
void preparePanesForSeries() {
  for (int i = 0; i < kMaxPanes; ++i) {
    g_panes[i].sliceIndex = g_state.sliceCount / 2;
    g_panes[i].mprIndex = 0;
    g_panes[i].layer = -1;
    g_paneDirty[i] = true;
  }
  g_selectedAnnotation = -1;
  g_cursor3d = Cursor3d{};
  g_cursorDragging = false;
  g_state.panX = 0.0f;
  g_state.panY = 0.0f;
  g_state.imageZoom = 1.0f;
  const Pane& active = g_panes[std::clamp(g_activePane, 0, kMaxPanes - 1)];
  g_state.viewMode = active.viewMode;
  g_state.mipMode = active.mipMode;
  g_allPanesDirty = true;
}


double pointSegmentDistance(double px, double py, double x0, double y0, double x1, double y1) {
  const double dx = x1 - x0, dy = y1 - y0;
  const double length2 = dx * dx + dy * dy;
  if (length2 < 1e-9) return std::hypot(px - x0, py - y0);
  const double t = std::clamp(((px - x0) * dx + (py - y0) * dy) / length2, 0.0, 1.0);
  return std::hypot(px - (x0 + t * dx), py - (y0 + t * dy));
}

// Попадание курсора в измерение на конкретной панели. VOI ловим по сечению
// его объёма, 2D — по линии или границе фигуры.
bool annotationHit(const Annotation& a, int pane, const PlaneView& view, int x, int y) {
  if (!a.hasVolume && a.pane != pane) return false;
  if (!a.hasVolume && a.sliceMode >= 0 &&
      (view.viewMode != a.sliceMode || view.index != a.sliceIndex)) {
    return false;
  }
  if (a.hasVolume) {
    double px = 0, py = 0, rx = 0, ry = 0;
    bool rectangle = false;
    if (!voiCrossSection(a, view, px, py, rx, ry, rectangle)) return false;
    double sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
    if (!planePixelToScreen(view.area, view.scale, px - rx, py - ry, sx0, sy0) ||
        !planePixelToScreen(view.area, view.scale, px + rx, py + ry, sx1, sy1)) {
      return false;
    }
    RECT box{};
    box.left = static_cast<LONG>(view.area.left + std::min(sx0, sx1)) - 6;
    box.right = static_cast<LONG>(view.area.left + std::max(sx0, sx1)) + 6;
    box.top = static_cast<LONG>(view.area.top + std::min(sy0, sy1)) - 6;
    box.bottom = static_cast<LONG>(view.area.top + std::max(sy0, sy1)) + 6;
    const POINT point{x, y};
    return PtInRect(&box, point) != FALSE;
  }
  const double lx = x - view.area.left;
  const double ly = y - view.area.top;
  double x0 = a.x0, y0 = a.y0, x1 = a.x1, y1 = a.y1;
  annotationPaneRect(a, view, x0, y0, x1, y1);
  if (a.tool == kToolRuler || a.tool == kToolArrow) {
    return pointSegmentDistance(lx, ly, x0, y0, x1, y1) <= 7.0;
  }
  if (a.tool == kToolAngle || a.tool == kToolPencil || a.tool == kToolArea) {
    std::vector<pet::Point2D> pts;
    if (a.hasPlane && !a.planePoints.empty()) {
      pts.reserve(a.planePoints.size());
      for (const pet::Point2D& pt : a.planePoints) {
        double sx = 0.0, sy = 0.0;
        if (planePixelToScreen(view.area, view.scale, pt.x, pt.y, sx, sy)) {
          pts.push_back({sx, sy});
        }
      }
    } else {
      pts = a.screenPoints;
    }
    if (pts.empty()) return false;
    const bool closed = a.tool == kToolArea;
    if (pet::pointPolylineDistance(lx, ly, pts, closed) <= 7.0) return true;
    if (closed && pet::pointInPolygon(lx, ly, pts)) return true;
    return false;
  }
  const double cx = (x0 + x1) * 0.5;
  const double cy = (y0 + y1) * 0.5;
  const double rx = std::max(std::fabs(x1 - x0) * 0.5, 2.0);
  const double ry = std::max(std::fabs(y1 - y0) * 0.5, 2.0);
  if (a.rect) {
    return std::fabs(lx - cx) <= rx + 4 && std::fabs(ly - cy) <= ry + 4;
  }
  const double nx = (lx - cx) / rx;
  const double ny = (ly - cy) / ry;
  return nx * nx + ny * ny <= 1.15;
}

void selectAnnotation(int index) {
  for (Annotation& a : g_annotations) a.selected = false;
  g_selectedAnnotation = index;
  if (index >= 0 && index < static_cast<int>(g_annotations.size())) {
    g_annotations[static_cast<std::size_t>(index)].selected = true;
  }
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

bool beginAnnotationEdit(int pane, int x, int y) {
  RECT client{};
  GetClientRect(g_state.window, &client);
  const int width = client.right - client.left;
  const int height = client.bottom - client.top;
  const PlaneView view = planeViewOf(pane, width, height);
  const auto edgeHandle = [&](double left, double top, double right, double bottom,
                              int sx, int sy, int& outHandle) -> bool {
    const double cx = (left + right) * 0.5;
    const double cy = (top + bottom) * 0.5;
    const double pts[8][2] = {
        {left, top}, {cx, top}, {right, top}, {right, cy},
        {right, bottom}, {cx, bottom}, {left, bottom}, {left, cy},
    };
    double best = 8.0;
    int hit = -1;
    for (int h = 0; h < 8; ++h) {
      const double d = std::hypot(sx - pts[h][0], sy - pts[h][1]);
      if (d <= best) {
        best = d;
        hit = h;
      }
    }
    outHandle = hit;
    return hit >= 0;
  };
  for (int i = static_cast<int>(g_annotations.size()) - 1; i >= 0; --i) {
    Annotation& a = g_annotations[static_cast<std::size_t>(i)];
    if (a.tool == kToolThresholdVoi) continue;   // у порогового свои ручки
    if (g_tool == kToolRuler && a.tool != kToolRuler) continue;
    if (!annotationHit(a, pane, view, x, y)) continue;
    selectAnnotation(i);
    if (a.tool == kToolArea || a.tool == kToolAngle || a.tool == kToolPencil) {
      g_annotationEdit = AnnotationEdit{};
      return true;
    }
    g_annotationEdit = AnnotationEdit{};
    g_annotationEdit.active = true;
    g_annotationEdit.pane = pane;
    g_annotationEdit.index = i;
    g_annotationEdit.startX = x;
    g_annotationEdit.startY = y;
    g_annotationEdit.x0 = a.x0;
    g_annotationEdit.y0 = a.y0;
    g_annotationEdit.x1 = a.x1;
    g_annotationEdit.y1 = a.y1;
    if (a.hasVolume) {
      double vpx = 0, vpy = 0, vrx = 0, vry = 0;
      bool shapeRect = false;
      if (!voiCrossSection(a, view, vpx, vpy, vrx, vry, shapeRect)) {
        g_annotationEdit.active = false;
        return true;
      }
      double sx0 = 0, sy0 = 0, sx1 = 0, sy1 = 0;
      if (!planePixelToScreen(view.area, view.scale, vpx - vrx, vpy - vry, sx0, sy0) ||
          !planePixelToScreen(view.area, view.scale, vpx + vrx, vpy + vry, sx1, sy1)) {
        g_annotationEdit.active = false;
        return true;
      }
      const double left = view.area.left + std::min(sx0, sx1);
      const double right = view.area.left + std::max(sx0, sx1);
      const double top = view.area.top + std::min(sy0, sy1);
      const double bottom = view.area.top + std::max(sy0, sy1);
      int handle = -1;
      if (edgeHandle(left, top, right, bottom, x, y, handle)) {
        g_annotationEdit.resize = true;
        g_annotationEdit.resizeHandle = handle;
        g_annotationEdit.startRadius =
            std::max(std::hypot(x - (left + right) * 0.5, y - (top + bottom) * 0.5), 4.0);
      } else {
        double px = 0, py = 0;
        if (!screenToImage(pane, x - view.area.left, y - view.area.top, view.scale, px, py) ||
            !imageToMmExact(px, py, g_annotationEdit.startMm)) {
          g_annotationEdit.active = false;
          return true;
        }
      }
      for (int axis = 0; axis < 3; ++axis) {
        g_annotationEdit.centreMm[axis] = a.centreMm[axis];
        g_annotationEdit.sizeMm[axis] = a.sizeMm[axis];
      }
    } else {
      // Экранные координаты на момент правки: дальше и перенос, и ручки
      // считаются от них (после зума они не совпадают с x0..y1 измерения).
      double px0 = a.x0, py0 = a.y0, px1 = a.x1, py1 = a.y1;
      annotationPaneRect(a, view, px0, py0, px1, py1);
      a.x0 = static_cast<int>(std::lround(px0));
      a.y0 = static_cast<int>(std::lround(py0));
      a.x1 = static_cast<int>(std::lround(px1));
      a.y1 = static_cast<int>(std::lround(py1));
      g_annotationEdit.x0 = a.x0;
      g_annotationEdit.y0 = a.y0;
      g_annotationEdit.x1 = a.x1;
      g_annotationEdit.y1 = a.y1;
      if (a.tool == kToolRoi) {
        const double left = view.area.left + std::min(a.x0, a.x1);
        const double right = view.area.left + std::max(a.x0, a.x1);
        const double top = view.area.top + std::min(a.y0, a.y1);
        const double bottom = view.area.top + std::max(a.y0, a.y1);
        int handle = -1;
        if (edgeHandle(left, top, right, bottom, x, y, handle)) {
          g_annotationEdit.resize = true;
          g_annotationEdit.resizeHandle = handle;
        }
      } else if (a.tool == kToolRuler) {
        // Концы линейки: тянем за ближний конец, второй остаётся на месте.
        const double ex0 = view.area.left + a.x0;
        const double ey0 = view.area.top + a.y0;
        const double ex1 = view.area.left + a.x1;
        const double ey1 = view.area.top + a.y1;
        const double d0 = std::hypot(x - ex0, y - ey0);
        const double d1 = std::hypot(x - ex1, y - ey1);
        if (std::min(d0, d1) <= 12.0) {
          g_annotationEdit.resize = true;
          g_annotationEdit.resizeHandle = d0 <= d1 ? 0 : 1;
        }
      }
    }
    SetCapture(g_state.window);
    return true;
  }
  if (g_selectedAnnotation >= 0) selectAnnotation(-1);
  return false;
}

void updateAnnotationEdit(int x, int y) {
  if (!g_annotationEdit.active) return;
  const int index = g_annotationEdit.index;
  if (index < 0 || index >= static_cast<int>(g_annotations.size())) return;
  Annotation& a = g_annotations[static_cast<std::size_t>(index)];
  if (a.hasVolume) {
    RECT client{};
    GetClientRect(g_state.window, &client);
    const PlaneView view = planeViewOf(g_annotationEdit.pane, client.right - client.left,
                                      client.bottom - client.top);
    if (g_annotationEdit.resize) {
      // Меняем диаметр сферы (или коробки) пропорционально расстоянию от центра
      // сечения до курсора — так уже поставленный VOI можно подправить мышью.
      double vpx = 0, vpy = 0, vrx = 0, vry = 0;
      bool shapeRect = false;
      Annotation probe = a;
      for (int axis = 0; axis < 3; ++axis) {
        probe.centreMm[axis] = g_annotationEdit.centreMm[axis];
        probe.sizeMm[axis] = g_annotationEdit.sizeMm[axis];
      }
      if (!voiCrossSection(probe, view, vpx, vpy, vrx, vry, shapeRect)) return;
      double sx = 0, sy = 0;
      if (!planePixelToScreen(view.area, view.scale, vpx, vpy, sx, sy)) return;
      const double cx = view.area.left + sx;
      const double cy = view.area.top + sy;
      const double dist = std::max(std::hypot(x - cx, y - cy), 4.0);
      const double scale = dist / std::max(g_annotationEdit.startRadius, 4.0);
      for (int axis = 0; axis < 3; ++axis) {
        a.sizeMm[axis] = std::clamp(g_annotationEdit.sizeMm[axis] * scale, 3.0, 300.0);
      }
    } else {
      double px = 0, py = 0;
      if (!screenToImage(g_annotationEdit.pane, x - view.area.left, y - view.area.top,
                         view.scale, px, py)) {
        return;
      }
      double cur[3] = {0, 0, 0};
      if (!imageToMmExact(px, py, cur)) return;
      for (int axis = 0; axis < 3; ++axis) {
        a.centreMm[axis] = g_annotationEdit.centreMm[axis] + (cur[axis] - g_annotationEdit.startMm[axis]);
      }
    }
  } else if (g_annotationEdit.resize && a.tool == kToolRuler) {
    RECT client{};
    GetClientRect(g_state.window, &client);
    const PlaneView view = planeViewOf(g_annotationEdit.pane, client.right - client.left,
                                      client.bottom - client.top);
    const double lx = static_cast<double>(x - view.area.left);
    const double ly = static_cast<double>(y - view.area.top);
    // 0 — начало линии, 1 — конец.
    if (g_annotationEdit.resizeHandle == 0) {
      a.x0 = static_cast<int>(std::lround(lx));
      a.y0 = static_cast<int>(std::lround(ly));
    } else {
      a.x1 = static_cast<int>(std::lround(lx));
      a.y1 = static_cast<int>(std::lround(ly));
    }
  } else if (g_annotationEdit.resize && a.tool == kToolRoi) {
    // Ручки ROI: 0 NW, 1 N, 2 NE, 3 E, 4 SE, 5 S, 6 SW, 7 W.
    double left = std::min(g_annotationEdit.x0, g_annotationEdit.x1);
    double right = std::max(g_annotationEdit.x0, g_annotationEdit.x1);
    double top = std::min(g_annotationEdit.y0, g_annotationEdit.y1);
    double bottom = std::max(g_annotationEdit.y0, g_annotationEdit.y1);
    RECT client{};
    GetClientRect(g_state.window, &client);
    const PlaneView view = planeViewOf(g_annotationEdit.pane, client.right - client.left,
                                      client.bottom - client.top);
    const double lx = static_cast<double>(x - view.area.left);
    const double ly = static_cast<double>(y - view.area.top);
    const int h = g_annotationEdit.resizeHandle;
    if (h == 0 || h == 6 || h == 7) left = lx;
    if (h == 2 || h == 3 || h == 4) right = lx;
    if (h == 0 || h == 1 || h == 2) top = ly;
    if (h == 4 || h == 5 || h == 6) bottom = ly;
    if (right < left + 4) right = left + 4;
    if (bottom < top + 4) bottom = top + 4;
    a.x0 = static_cast<int>(std::lround(left));
    a.y0 = static_cast<int>(std::lround(top));
    a.x1 = static_cast<int>(std::lround(right));
    a.y1 = static_cast<int>(std::lround(bottom));
  } else {
    const int dx = x - g_annotationEdit.startX;
    const int dy = y - g_annotationEdit.startY;
    a.x0 = g_annotationEdit.x0 + dx;
    a.y0 = g_annotationEdit.y0 + dy;
    a.x1 = g_annotationEdit.x1 + dx;
    a.y1 = g_annotationEdit.y1 + dy;
  }
  // t92u: готовые линейка/ROI рисуются из пикселей среза (hasPlane), а правка
  // двигала только экранные x0..y1. Поэтому во время протяжки линейка стояла
  // на месте (или прыгала), и размер «не менялся». Переносим новые экранные
  // концы обратно в пиксели среза — линия идёт за мышью сразу.
  if (!a.hasVolume && a.hasPlane && (a.tool == kToolRuler || a.tool == kToolRoi)) {
    RECT client{};
    GetClientRect(g_state.window, &client);
    const PlaneView view = planeViewOf(g_annotationEdit.pane, client.right - client.left,
                                      client.bottom - client.top);
    double px0 = 0, py0 = 0, px1 = 0, py1 = 0;
    if (screenToImage(g_annotationEdit.pane, a.x0, a.y0, view.scale, px0, py0) &&
        screenToImage(g_annotationEdit.pane, a.x1, a.y1, view.scale, px1, py1)) {
      a.planeX0 = px0;
      a.planeY0 = py0;
      a.planeX1 = px1;
      a.planeY1 = py1;
    }
  }
  if (!g_annotationEdit.moved &&
      (std::abs(x - g_annotationEdit.startX) > 2 || std::abs(y - g_annotationEdit.startY) > 2)) {
    g_annotationEdit.moved = true;
  }
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

// Пересчёт цифр после переноса VOI: область сдвинулась, статистика прежней
// уже не соответствует картинке.
void refreshVolumeAnnotation(Annotation& annotation) {
  const bool usePet = petLayerActive();
  if (!usePet && (!ensureCpuVolume() || g_state.volumeVoxels.empty())) return;
  const pet::VolumeGrid ct = ctGeometry();
  const pet::VolumeGrid& grid = usePet ? g_state.fusionVolume : ct;
  const std::int16_t* voxels = usePet ? g_state.fusionVolume.voxels.data()
                                      : g_state.volumeVoxels.data();
  const std::size_t count = usePet ? g_state.fusionVolume.voxels.size()
                                   : g_state.volumeVoxels.size();
  const double radiusMm = std::max(annotation.sizeMm[0], 2.0) * 0.5;
  const pet::MeasurementStats stats =
      annotation.rect ? pet::voiBox(grid, voxels, count, annotation.centreMm, annotation.sizeMm)
                      : pet::voiSphere(grid, voxels, count, annotation.centreMm, radiusMm);
  if (!stats.valid) {
    annotation.text = L"пусто";
    return;
  }
  if (usePet && suvShown()) {
    annotation.stats = stats;
    annotation.statsKind = 1;
    annotation.statsExtent = 2;
    const pet::MeasurementStats suv = pet::toSuv(stats, displaySuv());
    if (!annotation.rect) {
      const pet::SuvPeak peak =
          pet::suvPeakSphere(grid, voxels, count, annotation.centreMm, radiusMm);
      annotation.peakRaw = peak.valid ? peak.peak : 0.0;
      g_state.suvPeak = peak.valid ? peak.peak * displaySuv().factor : 0.0;
    }
    annotation.text = widen(pet::suvNormalizationName(displaySuv().normalization)) + L" ср " +
                      fmtNumber(suv.mean, 2) + L" · макс " + fmtNumber(suv.max, 2) +
                      (annotation.peakRaw > 0.0
                           ? L" · пик " + fmtNumber(annotation.peakRaw * displaySuv().factor, 2)
                           : L"") +
                      L" · V " + fmtNumber(stats.extent / 1000.0, 1) + L" см³";
    annotation.histogram = suv.histogram;
    annotation.histogramTitle =
        std::wstring(L"VOI · ПЭТ ") + widen(pet::suvNormalizationName(displaySuv().normalization));
    return;
  }
  const pet::MeasurementStats shownStats = usePet ? stats : niftiValueUnits(stats);
  annotation.stats = shownStats;
  annotation.statsKind = usePet ? 1 : 2;
  annotation.statsExtent = 2;
  annotation.text = (usePet ? L"ПЭТ " : L"") + std::wstring(L"ср ") +
                    fmtNumber(shownStats.mean) + L" · макс " + fmtNumber(shownStats.max, 0) +
                    L" · V " + fmtNumber(shownStats.extent / 1000.0, 1) + L" см³";
  annotation.histogram = shownStats.histogram;
  annotation.histogramTitle = usePet ? L"VOI · ПЭТ значения" : L"VOI · значения";
}

void endAnnotationEdit() {
  if (!g_annotationEdit.active) return;
  const int index = g_annotationEdit.index;
  const bool moved = g_annotationEdit.moved;
  g_annotationEdit = AnnotationEdit{};
  if (index >= 0 && index < static_cast<int>(g_annotations.size()) && moved) {
    Annotation& a = g_annotations[static_cast<std::size_t>(index)];
    if (a.hasVolume) refreshVolumeAnnotation(a);
    else finishAnnotation(a);
  }
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

void deleteSelectedAnnotation() {
  if (g_selectedAnnotation < 0 ||
      g_selectedAnnotation >= static_cast<int>(g_annotations.size())) {
    return;
  }
  const int index = g_selectedAnnotation;
  if (g_annotations[static_cast<std::size_t>(index)].tool == kToolThresholdVoi) {
    dropThresholdId(g_annotations[static_cast<std::size_t>(index)].thresholdId);
    g_handle = ThresholdHandleDrag{};
  }
  g_annotations.erase(g_annotations.begin() + index);
  g_selectedAnnotation = -1;
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

// Протокол измерений и снимок кадра рядом с exe. Клиницисту нужен след
// исследования: какие ROI/VOI ставились и что в них получилось.

bool g_loading = false;

// Сканирование идёт в UI-потоке, поэтому прокачиваем сообщения: иначе Windows
// помечает окно как «не отвечает» (AppHangTransient) и его закрывают.
// Пока streamPacsStudy обрабатывает пачку, kMsgRetrieve* нельзя диспатчить
// из pumpLoadMessages: иначе открытие серии реентрантно зовёт streamPacsStudy
// и прогресс/ingest ломаются. Сообщения возвращаем в очередь.
bool g_pacsStreamBusy = false;
bool g_pacsStreamFinishPending = false;
std::wstring g_pacsStreamFinishFolder;
void pumpLoadMessages(std::size_t done, std::size_t total) {
  MSG message{};
  while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
    if (message.message == WM_QUIT) {
      PostQuitMessage(0);
      break;
    }
    if (g_pacsStreamBusy &&
        (message.message == pacs_dialog::kMsgRetrieveProgress ||
         message.message == pacs_dialog::kMsgRetrieve)) {
      PostMessageW(message.hwnd, message.message, message.wParam, message.lParam);
      break;  // Do not immediately dequeue the same progress message again.
    }
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  updateLoadProgress(g_loadProgress.label, done, total);
  // Перерисовываем не чаще десяти раз в секунду: на трёх тысячах срезов
  // кадр на каждый файл только замедлял бы загрузку.
  const ULONGLONG now = GetTickCount64();
  if (g_state.window && now - g_loadProgressPainted >= 100) {
    g_loadProgressPainted = now;
    InvalidateRect(g_state.window, nullptr, FALSE);
    UpdateWindow(g_state.window);
  }
}


// Миниатюры сайдбара декодируются после открытия, по одной за проход цикла:
// на сетевой папке их синхронная сборка держала окно на «100%» около минуты.
void tickSeriesThumbs() {
  if (g_loading || g_pacsStreamBusy) return;
  if (g_thumbPending >= g_seriesPanel.records.size()) return;
  // Декод DICOM на каждый кадр главного цикла ронял fps до долей кадра на
  // исследовании с десятками серий после ПАКС. Не чаще ~12 превью/с.
  static ULONGLONG lastThumbTick = 0;
  const ULONGLONG nowThumb = GetTickCount64();
  if (nowThumb - lastThumbTick < 80) return;
  lastThumbTick = nowThumb;
  if (g_seriesPanel.thumbs.size() < g_seriesPanel.records.size()) {
    g_seriesPanel.thumbs.resize(g_seriesPanel.records.size());
  }
  while (g_thumbPending < g_seriesPanel.records.size() &&
         !g_seriesPanel.thumbs[g_thumbPending].empty()) {
    ++g_thumbPending;
  }
  if (g_thumbPending >= g_seriesPanel.records.size()) return;
  const pet::SeriesRecord& record = g_seriesPanel.records[g_thumbPending];
  const std::string& preview =
      record.previewPath.empty() ? record.firstPath : record.previewPath;
  std::vector<std::uint8_t> thumb = seriesThumbnail(preview);
  if (thumb.empty() && preview != record.firstPath) thumb = seriesThumbnail(record.firstPath);
  if (thumb.empty()) thumb.assign(1, 16);  // не пытаться снова на каждом кадре
  g_seriesPanel.thumbs[g_thumbPending] = std::move(thumb);
  ++g_thumbPending;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
}

// Открыть локальную папку/файл: DICOM-серия, папка с DICOM или папка с
// NIfTI-файлами (каждый .nii/.nii.gz — отдельная серия списка).
bool openLocalStudyPath(const std::wstring& path, bool quiet = false) {
  if (pathLooksLikeNiftiW(path)) return openNiftiAsSeries(path, quiet);
  std::error_code code;
  const auto probe = nativePath(path);
  if (std::filesystem::is_directory(probe, code)) {
    const std::vector<std::wstring> nifti = collectNiftiFilesInFolder(path);
    if (!nifti.empty()) {
      std::vector<pet::SeriesRecord> dicom;
      std::string err;
      pet::listDicomSeries(narrow(path), dicom, err, {});
      if (dicom.empty()) return openNiftiStudyFiles(nifti, quiet);
    }
  }
  return quiet ? openSeries(path, true) : openSeries(path, false, pumpLoadMessages);
}

void openFromUi(const std::wstring& path) {
  if (path.empty() || g_loading) return;
  g_loading = true;
  const bool isNifti = pathLooksLikeNiftiW(path);
  beginLoadProgress(isNifti ? L"Открытие NIfTI" : L"Открытие исследования");
  bool ok = false;
  if (isNifti) ok = openNiftiAsSeries(path, false);
  else ok = openLocalStudyPath(path);
  if (ok && !isNifti) SetWindowTextW(g_state.window, L"Aegleum 1.4.0");
  endLoadProgress();
  g_loading = false;
}

// Открыть несколько выбранных NIfTI-файлов: первый показываем, остальные —
// записями в панели серий (раньше каждый следующий файл затирал предыдущий).
void openNiftiFilesFromDialog(const std::vector<std::wstring>& files) {
  if (files.empty() || g_loading) return;
  g_loading = true;
  beginLoadProgress(L"Открытие NIfTI");
  bool ok = false;
  if (files.size() == 1) {
    ok = openLocalStudyPath(files.front());
  } else {
    ok = openNiftiStudyFiles(files, false);
  }
  endLoadProgress();
  g_loading = false;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

// Серии из следующей папки того же перетаскивания: список один, чтобы в нём
// были видны все сброшенные серии, а не только первая папка.
void appendSeriesFromRoot(const std::wstring& root) {
  std::vector<pet::SeriesRecord> records;
  std::string error;
  const bool dicomOk = pet::listDicomSeries(narrow(root), records, error, pumpLoadMessages);
  if (dicomOk) {
    for (pet::SeriesRecord& record : records) {
      const bool duplicate =
          std::any_of(g_seriesPanel.records.begin(), g_seriesPanel.records.end(),
                      [&](const pet::SeriesRecord& existing) {
                        return !existing.uid.empty() && existing.uid == record.uid;
                      });
      if (duplicate) continue;
      g_seriesPanel.thumbs.emplace_back();
      g_seriesPanel.records.push_back(std::move(record));
    }
  }
  // NIfTI-файлы папки (или сам файл) — отдельными записями, рядом с DICOM.
  if (pathLooksLikeNiftiW(root)) {
    appendNiftiRecord(root);
  } else {
    for (const std::wstring& file : collectNiftiFilesInFolder(root)) appendNiftiRecord(file);
  }
  g_seriesPanel.selected = seriesPanelIndex(g_state.series.seriesInstanceUid);
  g_seriesPanel.visible = true;
  g_state.sliceDirty = true;
}

// «Добавить к текущему»: серии из папки/архива дописываются в список слева,
// текущая открытая серия и раскладка не меняются.
void appendStudyPath(const std::wstring& path) {
  if (path.empty() || g_loading) return;
  const std::size_t before = g_seriesPanel.records.size();
  appendSeriesFromRoot(path);
  if (g_seriesPanel.records.size() == before) {
    showWarning(g_state.window,
                "в папке не найдено DICOM или NIfTI серий: " + narrow(path),
                L"Aegleum");
    return;
  }
  g_seriesPanel.visible = true;
  g_state.sliceDirty = true;
  InvalidateRect(g_state.window, nullptr, FALSE);
}

// Распаковать ZIP исследования во временную папку и вернуть её ("" — ошибка).
std::wstring unpackArchiveToTemp(const std::wstring& path) {
  wchar_t temp[MAX_PATH] = {0};
  if (!GetTempPathW(MAX_PATH, temp)) return {};
  const std::wstring target = std::wstring(temp) + L"pet-viewer-archive-" +
                              std::to_wstring(GetCurrentProcessId()) + L"-" +
                              std::to_wstring(GetTickCount64());
  std::string error;
  // Архив читается потоком: только DICOM, по файлу за раз, в четыре потока.
  // Прогресс — в строке в углу, а не в заголовке окна.
  beginLoadProgress(L"Распаковка архива");
  const int count = pet::extractZipStreaming(
      narrow(path), narrow(target), error,
      pet::ZipStreamProgress{[&](std::uint64_t doneBytes, std::uint64_t totalBytes,
                                 int doneFiles, int totalFiles) {
        updateLoadProgress(L"Распаковка архива " + std::to_wstring(doneFiles) + L"/" +
                               std::to_wstring(totalFiles),
                           static_cast<std::size_t>(doneBytes),
                           static_cast<std::size_t>(totalBytes));
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
          TranslateMessage(&message);
          DispatchMessageW(&message);
        }
        const ULONGLONG now = GetTickCount64();
        if (g_state.window && now - g_loadProgressPainted >= 100) {
          g_loadProgressPainted = now;
          InvalidateRect(g_state.window, nullptr, FALSE);
          UpdateWindow(g_state.window);
        }
      }});
  endLoadProgress();
  if (count < 0) {
    showWarning(g_state.window, "архив " + narrow(path) + ": " + error,
                L"Aegleum: архив");
    return {};
  }
  registerTempFolderForCleanup(target);
  return target;
}

// Перетащили один файл, папку, несколько папок или zip-архив: распаковываем
// архивы во временную папку, открываем первую серию, остальные кладём в список.
void openDroppedStudy(const std::vector<std::wstring>& paths) {
  if (paths.empty() || g_loading) return;
  std::vector<std::wstring> roots;
  for (const std::wstring& path : paths) {
    std::wstring lower = path;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    const bool archive = lower.size() > 4 && lower.compare(lower.size() - 4, 4, L".zip") == 0;
    if (!archive) {
      roots.push_back(path);
      continue;
    }
    const std::wstring target = unpackArchiveToTemp(path);
    if (!target.empty()) roots.push_back(target);
  }
  if (roots.empty()) return;
  if (roots.size() == 1 && pet::isModuleResultPath(nativePath(roots.front()))) {
    openModuleResultFromBundle(roots.front());
    return;
  }
  g_loading = true;
  const bool niftiDrop = roots.size() == 1 && pathLooksLikeNiftiW(roots.front());
  beginLoadProgress(niftiDrop ? L"Открытие NIfTI" : L"Открытие исследования");
  const bool opened = openLocalStudyPath(roots.front());
  if (opened && roots.size() > 1) {
    for (std::size_t i = 1; i < roots.size(); ++i) appendSeriesFromRoot(roots[i]);
  }
  endLoadProgress();
  g_loading = false;
  if (opened) SetWindowTextW(g_state.window, L"Aegleum 1.4.0");
}

// t88u: системный курсор при активном 3D-курсоре.
// Пока ЛКМ зажата и тянется 3D-курсор, системная стрелка скрыта полностью —
// виден только нарисованный крестик. При захвате мыши (SetCapture) Windows не
// шлёт WM_SETCURSOR, поэтому скрываем/возвращаем курсор явно.
bool g_cursor3dOsHidden = false;

bool pointOverCursor3dUi(POINT pt) {
  if (g_uiMenu.visible && PtInRect(&g_uiMenu.bounds, pt)) return true;
  if (g_layoutPopup.visible && PtInRect(&g_layoutPopup.bounds, pt)) return true;
  if (g_toolsPanel.visible && PtInRect(&g_toolsPanel.bounds, pt)) return true;
  if (g_pacsPanel.visible && PtInRect(&g_pacsPanel.bounds, pt)) return true;
  return false;
}

void applyCursor3dPointer(HWND window) {
  POINT pt{};
  GetCursorPos(&pt);
  ScreenToClient(window, &pt);
  if (g_cursorDragging) {
    SetCursor(nullptr);
    g_cursor3dOsHidden = true;
    return;
  }
  if (g_tool == kToolCursor3d && paneAt(pt.x, pt.y) >= 0 && !pointOverCursor3dUi(pt)) {
    SetCursor(LoadCursorW(nullptr, IDC_CROSS));
  } else {
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
  }
  g_cursor3dOsHidden = false;
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_SETCURSOR:
      if (LOWORD(lParam) == HTCLIENT &&
          (g_tool == kToolCursor3d || g_cursorDragging || g_cursor3dOsHidden)) {
        applyCursor3dPointer(window);
        return TRUE;
      }
      break;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
    case WM_CHAR:
      // Текст вводится только в формах (сейчас — настройка ПАКС): остальные
      // клавиши работают как команды и не должны попадать в поля.
      if (pacsPanelChar(static_cast<wchar_t>(wParam))) return 0;
      break;
    case WM_PAINT: {
      // Кадр обязан восстанавливаться сам. Без этого после перекрытия окна
      // (или первого показа) оставался чёрный прямоугольник: изображение
      // появлялось только на время, пока листали срезы.
      PAINTSTRUCT paint{};
      BeginPaint(window, &paint);
      EndPaint(window, &paint);
      render(window);
      return 0;
    }
    case kMsgUpdateCheckDone:
      onUpdateCheckDone(window);
      return 0;
    case WM_APP + 211:  // kMsgPacsStreamApply
      applyPacsStreamResult(lParam);
      return 0;
    case kMsgCoregProgress: {
      int percent = g_coregJob.percent.load();
      std::string stage;
      {
        std::lock_guard<std::mutex> lock(g_coregJob.mutex);
        stage = g_coregJob.stage;
      }
      const std::wstring label = L"Корегистрация: " + widen(stage);
      updateLoadProgress(label, static_cast<std::size_t>(std::clamp(percent, 0, 100)), 100);
      g_coreg.status = label;
      if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
      return 0;
    }
    case kMsgCoregDone:
      endLoadProgress();
      applyCoregistrationOutcome();
      return 0;
    case kMsgToolResultReady:
      // Модуль отработал: результат открывается в своей вкладке, панель
      // инструментов (прогресс/параметры) больше не нужна и скрывается.
      g_toolsPanel.visible = false;
      applyPendingModuleResults();
      return 0;
    case kMsgModuleInstallDone:
      toolsOnInstallDone();
      return 0;
    case pacs_dialog::kMsgRetrieveProgress: {
      std::unique_ptr<pacs_dialog::RetrieveProgress> progress(
          reinterpret_cast<pacs_dialog::RetrieveProgress*>(lParam));
      if (!progress) return 0;
      if (wParam <= 2) progress->mode = static_cast<int>(wParam);
      const int mode = progress->mode;
      setPacsOpenMode(mode);
      if (pacs_dialog::g.window && IsWindow(pacs_dialog::g.window)) {
        if (mode == 2) {
          pacs_dialog::setStatus(L"Получено файлов: " + std::to_wstring(progress->count) +
                                 L" — для другого окна");
        } else if (mode == 1) {
          pacs_dialog::setStatus(L"Получено файлов: " + std::to_wstring(progress->count) +
                                 L" — добавляю к текущему");
        } else {
          pacs_dialog::setStatus(L"Получено файлов: " + std::to_wstring(progress->count) +
                                 L" — просмотрщик открывает по мере поступления");
        }
      }
      if (mode == 1 || mode == 2) return 0;
      streamPacsStudy(progress->folder, progress->count, false, &progress->files);
      return 0;
    }
    case pacs_dialog::kMsgFind: {
      pacs_dialog::g.busy = false;
      std::unique_ptr<pacs_dialog::FindResult> result(
          reinterpret_cast<pacs_dialog::FindResult*>(lParam));
      if (!result) return 0;
      pacs_dialog::g.lastFindError = result->error;
      if (pacs_dialog::g.window && IsWindow(pacs_dialog::g.window)) {
        pacs_dialog::g.found = std::move(result->studies);
        pacs_dialog::fillStudyList();
        if (!pacs_dialog::g.lastFindError.empty() && pacs_dialog::g.found.empty()) {
          pacs_dialog::setStatus(L"Поиск: " + widen(pacs_dialog::g.lastFindError));
        } else {
          pacs_dialog::setStatus(L"Найдено исследований: " +
                                 std::to_wstring(pacs_dialog::g.found.size()) +
                                 L" — выберите и нажмите «Открыть исследование»");
        }
      }
      return 0;
    }
    case pacs_dialog::kMsgRetrieve: {
      std::unique_ptr<pacs_dialog::RetrieveResult> result(
          reinterpret_cast<pacs_dialog::RetrieveResult*>(lParam));
      if (!result) return 0;
      if (wParam <= 2) result->mode = static_cast<int>(wParam);
      const int mode = result->mode;
      if (result->finalJob) pacs_dialog::g.busy = false;
      if (result->ok) registerTempFolderForCleanup(result->folder);
      if (!result->ok) {
        if (pacs_dialog::g.window && IsWindow(pacs_dialog::g.window)) {
          pacs_dialog::setStatus(L"Получение: " + widen(result->error));
          ShowWindow(pacs_dialog::g.window, SW_SHOW);
        }
        return 0;
      }
      setPacsOpenMode(mode);
      if (mode == 2) {
        if (pacs_dialog::g.window && IsWindow(pacs_dialog::g.window)) {
          pacs_dialog::setStatus(L"Получено, открываю в другом окне…");
        }
        // Ждём конца пакета: все полученные папки — в одно новое окно.
        queuePacsFolderForNewWindow(result->folder, result->finalJob);
        if (pacs_dialog::g.window && IsWindow(pacs_dialog::g.window)) {
          pacs_dialog::setStatus(result->finalJob ? L"Открыто в другом окне"
                                                  : L"Получено, жду остальные серии…");
        }
        return 0;
      }
      if (mode == 1) {
        if (pacs_dialog::g.window && IsWindow(pacs_dialog::g.window)) {
          pacs_dialog::setStatus(L"Получено, добавляю к текущему…");
        }
        appendStudyFromPacs(result->folder);
        if (pacs_dialog::g.window && IsWindow(pacs_dialog::g.window)) {
          pacs_dialog::setStatus(L"Добавлено к текущему");
        }
        if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
        SetForegroundWindow(window);
        return 0;
      }
      if (pacs_dialog::g.window && IsWindow(pacs_dialog::g.window)) {
        pacs_dialog::setStatus(L"Получено, открываю в просмотрщике…");
      }
      streamPacsStudy(result->folder, 0, true);
      if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
      SetForegroundWindow(window);
      if (result->finalJob && pacs_dialog::g.window && IsWindow(pacs_dialog::g.window)) {
        DestroyWindow(pacs_dialog::g.window);
      }
      return 0;
    }
    case WM_ERASEBKGND:
      // Фон рисует D3D. Если дать Windows стереть его кистью, между стиранием
      // и кадром видно чёрное поле — оно и мигало при листании.
      return 1;
    case WM_SIZE:
      resize(LOWORD(lParam), HIWORD(lParam));
      return 0;
    case WM_DROPFILES: {
      HDROP drop = reinterpret_cast<HDROP>(wParam);
      const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
      std::vector<std::wstring> paths;
      for (UINT i = 0; i < count; ++i) {
        std::wstring path(32768, L'\0');
        const UINT length = DragQueryFileW(drop, i, path.data(), 32768);
        path.resize(length);
        if (!path.empty()) paths.push_back(path);
      }
      DragFinish(drop);
      openDroppedStudy(paths);
      SetForegroundWindow(window);
      return 0;
    }
    case WM_MOUSEWHEEL: {
      const bool up = GET_WHEEL_DELTA_WPARAM(wParam) > 0;
      const int modifiers = GET_KEYSTATE_WPARAM(wParam);
      // Колесо относится к панели под курсором, а не к последней нажатой.
      {
        POINT wheel{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(window, &wheel);
        if (seriesPanelHit(wheel.x, wheel.y)) {
          // Граница: дальше не крутим и не перерисовываем — иначе глитч.
          RECT client{};
          GetClientRect(window, &client);
          const int viewH = std::max(1, static_cast<int>(client.bottom) - kPanelHeight - 66 - 8);
          const int rows = static_cast<int>(g_seriesPanel.records.size());
          // Грубая оценка высоты списка (без заголовков групп): достаточно
          // для упора; точный clamp всё равно делает drawSeriesPanel.
          int headers = 0;
          {
            std::map<std::string, int> seen;
            for (std::size_t ri = 0; ri < g_seriesPanel.records.size(); ++ri) {
              const pet::SeriesRecord& rec = g_seriesPanel.records[ri];
              std::string key = rec.studyUid;
              if (key.empty()) key = rec.patientName + "|" + rec.studyDate + "|" + rec.studyDescription;
              if (key.empty()) key = "__study_" + std::to_string(ri);
              if (seen.emplace(key, 0).second) ++headers;
            }
            if (headers <= 1) headers = 0;
          }
          const int totalH = rows * kSeriesRowHeight + headers * kSeriesHeaderHeight;
          const int maxPx = std::max(0, totalH - viewH);
          const int maxRows = maxPx <= 0 ? 0 : (maxPx + kSeriesRowHeight - 1) / kSeriesRowHeight;
          const int next = std::clamp(g_seriesPanel.scroll + (up ? -3 : 3), 0, maxRows);
          if (next == g_seriesPanel.scroll) return 0;
          g_seriesPanel.scroll = next;
          g_state.sliceDirty = true;
          InvalidateRect(window, nullptr, FALSE);
          return 0;
        }
      }
      {
        // Колесо над панелью инструментов меняет параметр под курсором.
        POINT wheel{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(window, &wheel);
        if (toolsPanelWheel(wheel.x, wheel.y, GET_WHEEL_DELTA_WPARAM(wParam))) return 0;
        if (handleModuleResultWheel(wheel.x, wheel.y, GET_WHEEL_DELTA_WPARAM(wParam))) return 0;
        // «Форточка» (Shift+колесо = размер) и «Двигать B» (Shift+колесо = поворот вокруг нормали).
        if (isCoregTabActive() && g_coreg.subtract && g_coreg.subtractDisplayPane >= 0 &&
            (modifiers & MK_SHIFT)) {
          RECT client{};
          GetClientRect(window, &client);
          const RECT subArea = paneRect(g_coreg.subtractDisplayPane,
                                        client.right - client.left, client.bottom - client.top);
          if (wheel.x >= subArea.left && wheel.x < subArea.right &&
              wheel.y >= subArea.top && wheel.y < subArea.bottom) {
            if (g_coreg.manualAlignMode) {
              const double stepDeg = up ? 0.5 : -0.5;
              const int vm = g_panes[g_coreg.subtractDisplayPane].viewMode;
              if (vm == 2) g_coreg.linkParams.rotateYDeg += stepDeg;
              else if (vm == 3) g_coreg.linkParams.rotateXDeg += stepDeg;
              else g_coreg.linkParams.rotateZDeg += stepDeg;
              g_coreg.linkActive = true;
              if (g_coreg.neighborReady && !g_coreg.fixedGrid.empty() && !g_coreg.movingGrid.empty()) {
                pet::resampleOntoRigid(g_coreg.movingGrid, g_coreg.fixedGrid, g_coreg.linkParams,
                                       g_coreg.aligned);
              }
              wchar_t sb[128];
              swprintf(sb, 128, L"Серия B смещена вручную · Δ %.1f/%.1f/%.1f мм · ∠ %.1f/%.1f/%.1f°",
                       g_coreg.linkParams.translateX, g_coreg.linkParams.translateY,
                       g_coreg.linkParams.translateZ, g_coreg.linkParams.rotateXDeg,
                       g_coreg.linkParams.rotateYDeg, g_coreg.linkParams.rotateZDeg);
              g_coreg.status = sb;
              ++g_frameEpoch;
              g_allPanesDirty = true;
              g_state.sliceDirty = true;
              InvalidateRect(window, nullptr, FALSE);
              return 0;
            }
            if (g_coreg.revealActive) {
              g_coreg.revealSizeFrac =
                  std::clamp(g_coreg.revealSizeFrac + (up ? 0.04 : -0.04), 0.10, 0.78);
              ++g_frameEpoch;
              g_allPanesDirty = true;
              g_state.sliceDirty = true;
              InvalidateRect(window, nullptr, FALSE);
              return 0;
            }
          }
        }
      }
      // Alt+колесо над изображением — порог карты (со Shift — верхняя отсечка).
      if (currentMapOverlay() != nullptr && (GetKeyState(VK_MENU) & 0x8000) != 0) {
        mapAdjustThreshold(up ? 1 : -1, (GetKeyState(VK_SHIFT) & 0x8000) != 0);
        return 0;
      }
      {
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(window, &point);
        const int hovered = paneAt(point.x, point.y);
        if (hovered >= 0) activatePane(hovered);
      }
      if (g_state.mipMode) {
        if (g_state.viewMode == 5) {
          // VR: колесо — зум, Ctrl+колесо — окно (для ПЭТ в 3D),
          // Shift+колесо — непрозрачность. ПКМ по-прежнему тянет W/L.
          if (modifiers & MK_CONTROL) {
            g_state.windowWidth =
                std::clamp(g_state.windowWidth * (up ? 1.15f : 1.0f / 1.15f), 1.0f, 1.0e7f);
          } else if (modifiers & MK_SHIFT) {
            g_state.vrOpacity = std::clamp(g_state.vrOpacity * (up ? 1.15 : 1.0 / 1.15), 0.05, 1.0);
          } else {
            g_state.mipZoom = std::clamp(g_state.mipZoom * (up ? 1.12 : 1.0 / 1.12), 0.35, 8.0);
          }
        } else {
          // MIP листается как обычное окно: колесо ведёт слой по объёму.
          // Толщина слоя — Shift+колесо, масштаб — Ctrl+колесо.
          if (modifiers & MK_CONTROL) {
            g_state.mipZoom = std::clamp(g_state.mipZoom * (up ? 1.12 : 1.0 / 1.12), 0.35, 8.0);
          } else if (modifiers & MK_SHIFT) {
            const double minimum = std::max(0.5, static_cast<double>(sliceSpacingMm()));
            g_state.mipSlabMm =
                std::clamp(g_state.mipSlabMm * (up ? 1.25 : 1.0 / 1.25), minimum, 400.0);
          } else {
            const double stepMm = std::max(1.0, static_cast<double>(sliceSpacingMm()) * 2.0);
            g_state.mipSlabOffsetMm = std::clamp(
                g_state.mipSlabOffsetMm + (up ? -stepMm : stepMm), -200.0, 200.0);
          }
        }
        g_state.sliceDirty = true;
        return 0;
      }
      if (modifiers & MK_CONTROL) {
        applyPanZoom(g_state.panX, g_state.panY,
                     std::clamp(g_state.imageZoom * (up ? 1.12f : 1.0f / 1.12f), 0.35f, 8.0f));
        return 0;
      }
      // 4D NIfTI: Shift+колесо листает кадры времени.
      if ((modifiers & MK_SHIFT) && g_state.memoryVolume && niftiFrameCount() > 1) {
        if (niftiStepFrame(up ? -1 : 1)) {
          InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
      }
      const int wheelCount = g_state.viewMode >= 1 && g_state.viewMode <= 3
                                 ? mprSliceCount()
                                 : g_state.sliceCount;
      const double wheelNow = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now().time_since_epoch()).count();
      const int wheelSteps = pet::wheelScrollSteps(
          g_wheelScroll, GET_WHEEL_DELTA_WPARAM(wParam), wheelNow, wheelCount,
          g_activePane, g_state.viewMode, g_state.series.seriesInstanceUid);
      if (wheelSteps != 0) {
        step(wheelSteps);
        InvalidateRect(window, nullptr, FALSE);
      }
      return 0;
    }
    case WM_RBUTTONDOWN:
      if (g_uiMenu.visible) {
        g_uiMenu.visible = false;
        g_state.sliceDirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g_angleDraftActive) {
        g_angleDraftActive = false;
        g_draft = Annotation{};
        g_state.sliceDirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      // Правая кнопка в панели просмотра — зум (как просил пользователь).
      // В окне ПАКСа ПКМ по-прежнему открывает контекстное меню списка.
      {
        const int px = GET_X_LPARAM(lParam);
        const int py = GET_Y_LPARAM(lParam);
        if (toolsPanelClick(px, py, true)) return 0;
        if (pacsPanelClick(px, py, true)) return 0;
        if (seriesPanelHit(px, py)) {
          const int row = seriesPanelRowAt(px, py);
          if (row >= 0) applySeriesSelection(row, true);
          return 0;
        }
      }
      {
        const int hovered = paneAt(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        if (hovered >= 0) activatePane(hovered);
      }
      if (g_vol3d.visible && g_vol3d.scissorActive) {
        const int rx = GET_X_LPARAM(lParam);
        const int ry = GET_Y_LPARAM(lParam);
        if (!vol3dPanelHit(rx, ry) && paneAt(rx, ry) >= 0) {
          g_vol3d.lassoActive = true;
          g_vol3d.lassoKeepInside = true;
          g_vol3d.lassoScreenPts.clear();
          g_vol3d.lassoScreenPts.push_back(POINT{rx, ry});
          SetCapture(window);
          InvalidateRect(window, nullptr, FALSE);
          return 0;
        }
      }
      if (g_vol3d.visible && g_vol3d.mode == 3 &&
          vol3dChromeHitId(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)) == 17) {
        showCinematicQualityMenu();
        return 0;
      }
      if (g_vol3d.visible &&
          vol3dChromeHitId(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)) == 12) {
        g_vol3d.scissorKeepInside = !g_vol3d.scissorKeepInside;
        g_vol3d.scissorActive = true;
        g_vol3d.status = g_vol3d.scissorKeepInside
                             ? L"3D-ножницы: режим «Оставить внутри»"
                             : L"3D-ножницы: режим «Вырезать внутри»";
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      SetCapture(window);
      g_navDragging = true;
      g_rbuttonZoom = true;
      g_navStartX = GET_X_LPARAM(lParam);
      g_navStartY = GET_Y_LPARAM(lParam);
      g_navPanX = g_state.panX;
      g_navPanY = g_state.panY;
      g_navZoom = g_state.imageZoom;
      g_vol3d.navStartMipZoom = g_state.mipZoom;
      return 0;
    case WM_MBUTTONDOWN: {
      // Средняя кнопка на шкале окна ПЭТ двигает окно фьюжна; иначе — W/L.
      int pane = -1;
      if (fusionScaleHit(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), pane)) {
        g_fusionScaleDrag = FusionScaleDrag{};
        g_fusionScaleDrag.active = true;
        g_fusionScaleDrag.pane = pane;
        g_fusionScaleDrag.startY = GET_Y_LPARAM(lParam);
        g_fusionScaleDrag.low = g_state.fusionParams.lowPercentile;
        g_fusionScaleDrag.high = g_state.fusionParams.highPercentile;
        {
          const pet::FusionWindow window =
              pet::fusionWindowFor(g_state.fusionVolume, g_state.fusionParams);
          g_fusionScaleDrag.lowValue = window.low;
          g_fusionScaleDrag.highValue = window.high;
          g_fusionScaleDrag.spanValue = std::max(window.high - window.low, 1e-9);
        }
        g_fusionScaleDrag.widen = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        SetCapture(window);
        return 0;
      }
      {
        const int hovered = paneAt(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        if (hovered >= 0) activatePane(hovered);
      }
      SetCapture(window);
      g_state.windowDragging = true;
      // t73u: W/L на карте вычитания управляет шкалой Δ и порогом, а не серым окном.
      g_coreg.subtractWlDrag = isCoregTabActive() && g_coreg.subtract &&
                               g_coreg.subtractDisplayPane >= 0 &&
                               g_activePane == g_coreg.subtractDisplayPane;
      if (g_coreg.subtractWlDrag) {
        g_coreg.subtractDragRange = g_coreg.subtractRange;
        g_coreg.subtractDragThreshold = g_coreg.subtractThreshold;
        g_coreg.subtractHud = true;
      }
      g_state.dragX = GET_X_LPARAM(lParam);
      g_state.dragY = GET_Y_LPARAM(lParam);
      g_state.dragWindowWidth = g_state.windowWidth;
      g_state.dragWindowLevel = g_state.windowLevel;
      return 0;
    }
    case WM_LBUTTONDOWN: {
      const int px = GET_X_LPARAM(lParam);
      const int py = GET_Y_LPARAM(lParam);
      // Меню и панель корегистрации поверх всего остального.
      if (uiMenuClick(px, py)) return 0;
      // t77u: press visual first (UpdateWindow), action on LBUTTONUP.
      if (g_vol3d.visible) {
        g_vol3d.chromePress = vol3dChromeHitId(px, py);
        if (g_vol3d.chromePress >= 0) {
          InvalidateRect(window, nullptr, FALSE);
          UpdateWindow(window);
          SetCapture(window);
          return 0;
        }
      }
      if (g_coreg.visible) {
        g_coreg.chromePress = coregChromeHitId(px, py);
        if (g_coreg.chromePress >= 0) {
          InvalidateRect(window, nullptr, FALSE);
          UpdateWindow(window);
          SetCapture(window);
          return 0;
        }
      }
      // Tab press feedback (action on LBUTTONUP).
      {
        ensureWorkspaceInit();
        int tabHit = -1;
        for (int i = 0; i < static_cast<int>(g_tabs.size()); ++i) {
          const RECT& r = g_tabs[static_cast<std::size_t>(i)].tabRect;
          if (r.right > r.left && px >= r.left && px < r.right && py >= r.top && py < r.bottom) {
            tabHit = i;
            break;
          }
        }
        if (tabHit >= 0 || (g_tabs.size() > 1 && py >= kPanelHeight &&
                            py < kPanelHeight + kTabBarHeight)) {
          g_tabPress = tabHit;
          InvalidateRect(window, nullptr, FALSE);
          UpdateWindow(window);
          if (tabHit >= 0) SetCapture(window);
          return 0;
        }
      }
      if (handleModuleResultClick(px, py)) return 0;
      // Интерактивные режимы вкладки вычитания: «Двигать B» и «Форточка».
      if (isCoregTabActive() && g_coreg.subtract && g_coreg.subtractDisplayPane >= 0 &&
          (g_coreg.manualAlignMode || g_coreg.revealActive)) {
        RECT client{};
        GetClientRect(window, &client);
        const RECT subArea = paneRect(g_coreg.subtractDisplayPane,
                                      client.right - client.left, client.bottom - client.top);
        if (px >= subArea.left && px < subArea.right && py >= subArea.top && py < subArea.bottom) {
          if (g_coreg.manualAlignMode) {
            g_coreg.manualDragging = true;
            g_coreg.manualRotating = (wParam & MK_SHIFT) != 0;
            g_coreg.manualDragStartX = px;
            g_coreg.manualDragStartY = py;
            g_coreg.manualStartParams = g_coreg.linkParams;
            if (!g_coreg.linkActive && !g_coreg.fixedGrid.empty()) {
              pet::volumePointMm(g_coreg.fixedGrid, g_coreg.fixedGrid.width / 2,
                                 g_coreg.fixedGrid.height / 2, g_coreg.fixedGrid.depth / 2,
                                 g_coreg.linkCenter);
              g_coreg.linkActive = true;
            }
            SetCapture(window);
            InvalidateRect(window, nullptr, FALSE);
            return 0;
          }
          if (g_coreg.revealActive) {
            g_coreg.revealDragging = true;
            const double bw = std::max(1.0, static_cast<double>(subArea.right - subArea.left));
            const double bh = std::max(1.0, static_cast<double>(subArea.bottom - subArea.top));
            g_coreg.revealNormX = std::clamp((px - subArea.left) / bw, 0.05, 0.95);
            g_coreg.revealNormY = std::clamp((py - subArea.top) / bh, 0.05, 0.95);
            SetCapture(window);
            ++g_frameEpoch;
            g_allPanesDirty = true;
            g_state.sliceDirty = true;
            InvalidateRect(window, nullptr, FALSE);
            return 0;
          }
        }
      }
      {
        // Полоса прокрутки срезов у правого края окна.
        RECT client{};
        GetClientRect(window, &client);
        int barPane = -1;
        if (paneScrollbarHit(px, py, client.right - client.left, client.bottom - client.top,
                             barPane)) {
          g_scrollbarDragPane = barPane;
          SetCapture(window);
          scrollPaneToY(barPane, py, client.right - client.left, client.bottom - client.top);
          return 0;
        }
        if (handleModuleResultMouseDown(px, py, client.right - client.left,
                                        client.bottom - client.top)) {
          return 0;
        }
      }
      if (thresholdLabelClick(px, py)) return 0;
      if (thresholdModeClick(px, py)) return 0;
      if (seriesPanelHit(px, py)) {
        POINT point{px, py};
        if (PtInRect(&g_seriesPanel.closeRect, point)) {
          toggleSeriesPanel();
          return 0;
        }
        const int row = seriesPanelRowAt(px, py);
        if (row >= 0) {
          // Ctrl+клик — сразу второе окно с этой серией (ПЭТ показывается
          // отдельно, без подложки), без перетаскивания.
          if (GetKeyState(VK_CONTROL) & 0x8000) {
            const bool petRow =
                row < static_cast<int>(g_seriesPanel.records.size()) &&
                g_seriesPanel.records[static_cast<std::size_t>(row)].modality == "PT";
            openSeriesInNewPane(row);
            InvalidateRect(window, nullptr, FALSE);
            return 0;
          }
          g_seriesPanel.drag = row;
          g_seriesPanel.dragMoved = false;
          g_seriesPanel.dragFrom = point;
          g_seriesPanel.dragPos = point;
          SetCapture(window);
          InvalidateRect(window, nullptr, FALSE);
        }
        return 0;  // клик по панели серий не уходит в изображение
      }
      // Сначала панель: press-feedback сразу, действие — на LBUTTONUP.
      int action = -1;
      if (panelClick(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), action)) {
        if (g_vol3d.visible &&
            (action == kActionAxial || action == kActionCoronal || action == kActionSagittal)) {
          return 0;  // t79u: AX/COR/SAG заблокированы в 3D
        }
        if (action >= 0) {
          // Find button index for press visual.
          int pressIdx = -1;
          for (int i = 0; i < kActionCount; ++i) {
            if (g_panelButtons[i].action == action && !g_panelButtons[i].hidden) {
              pressIdx = i;
              break;
            }
          }
          g_state.panelPress = pressIdx;
          g_state.panelSignature.clear();  // force rebuild
          InvalidateRect(window, nullptr, FALSE);
          UpdateWindow(window);
          SetCapture(window);
          // Keep pending action in panelPress mapping; perform on UP.
          g_state.panelHover = pressIdx;
        }
        return 0;
      }
      {
        POINT point{px, py};
        if (g_suvChipRect.right > g_suvChipRect.left &&
            PtInRect(&g_suvChipRect, point) != FALSE) {
          cycleSuvMode();
          return 0;
        }
      }
      {
        int rows = 0, cols = 0;
        if (layoutPopupHit(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), rows, cols)) {
          if (rows > 0) {
            setLayout(rows, cols);
            g_layoutPopup.visible = false;
          }
          InvalidateRect(window, nullptr, FALSE);
          return 0;
        }
        if (g_layoutPopup.visible) {
          g_layoutPopup.visible = false;
          InvalidateRect(window, nullptr, FALSE);
        }
      }
      // ПАКС выше панели инструментов: если обе открыты, клики принадлежат
      // верхней панели, а не той, что под ней.
      if (pacsPanelClick(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam))) return 0;
      if (g_toolsPanel.visible) {
        const int press = toolsPanelChromeHit(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        if (press != g_toolsPanel.chromePress) {
          g_toolsPanel.chromePress = press;
          InvalidateRect(window, nullptr, FALSE);
          UpdateWindow(window);
        }
      }
      if (toolsPanelClick(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam))) return 0;
      {
        // Крестики окон-панелей — под плавающими панелями: если панель
        // инструментов закрывает крестик правого окна, клик по её «x» должен
        // закрывать панель, а не окно под ней.
        POINT point{px, py};
        for (int i = 0; i < g_layout && i < kMaxPanes; ++i) {
          if (g_paneCloseRects[i].right > g_paneCloseRects[i].left &&
              PtInRect(&g_paneCloseRects[i], point)) {
            closeViewerPane(i);
            return 0;
          }
        }
      }
      {
        POINT mapPoint{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (PtInRect(&g_mapThrMinusRect, mapPoint)) { mapAdjustThreshold(-1, false); return 0; }
        if (PtInRect(&g_mapThrPlusRect, mapPoint)) { mapAdjustThreshold(1, false); return 0; }
        if (PtInRect(&g_mapUpperMinusRect, mapPoint)) { mapAdjustThreshold(-1, true); return 0; }
        if (PtInRect(&g_mapUpperPlusRect, mapPoint)) { mapAdjustThreshold(1, true); return 0; }
      }
      // Клик выбирает панель: все клавиши и кнопки применяются к ней.
      const int x = GET_X_LPARAM(lParam);
      const int y = GET_Y_LPARAM(lParam);
      const int pane = paneAt(x, y);
      if (pane < 0) return 0;
      const int previousPane = g_activePane;
      activatePane(pane);
      RECT client{};
      GetClientRect(window, &client);
      const RECT paneArea = paneRect(pane, client.right - client.left, client.bottom - client.top);
      // Ручка угла куба: тянем рамку, а не начинаем новое измерение.
      // Пока выбран инструмент измерения, клик принадлежит ему: иначе сфера
      // после порогового VOI только таскала уже поставленный куб.
      if (g_tool == kToolNone && startThresholdHandle(pane, x, y)) {
        // Внутри куба может лежать сфера. Клик по ней переносит сферу,
        // а не куб. Ручку на границе куба это не отменяет.
        const bool sphereUnderCursor = !g_handle.move ? false : [&]() {
          RECT rc{};
          GetClientRect(window, &rc);
          const PlaneView view = planeViewOf(pane, rc.right - rc.left, rc.bottom - rc.top);
          for (const Annotation& a : g_annotations) {
            if (a.tool == kToolThresholdVoi || !a.hasVolume) continue;
            if (annotationHit(a, pane, view, x, y)) return true;
          }
          return false;
        }();
        if (!sphereUnderCursor) {
          // t91u: клик по пороговому VOI выделяет его — Delete удалит именно его.
          for (int i = 0; i < static_cast<int>(g_annotations.size()); ++i) {
            const Annotation& ta = g_annotations[static_cast<std::size_t>(i)];
            if (ta.tool == kToolThresholdVoi && ta.thresholdId == g_handle.thresholdId) {
              selectAnnotation(i);
              break;
            }
          }
          SetCapture(window);
          InvalidateRect(window, nullptr, FALSE);
          return 0;
        }
        g_handle = ThresholdHandleDrag{};
      }
      if (g_tool == kToolCursor3d) {
        // Клик по другому окну только делает его активным.
        // Иначе переход на ПЭТ ставил 3D-курсор в точку клика и уводил
        // аксиальный фьюжн с текущего среза.
        if (pane != previousPane) {
          InvalidateRect(window, nullptr, FALSE);
          return 0;
        }
        g_cursorDragging = true;
        placeCursor3d(pane, x, y);
        SetCapture(window);
        // Стрелка исчезает сразу при нажатии: остаётся только крестик.
        SetCursor(nullptr);
        g_cursor3dOsHidden = true;
        return 0;
      }
      // t92u: при выбранной линейке клик по уже поставленной линейке (конец или
      // сама линия) правит её, а не начинает новую.
      if ((g_tool == kToolNone || g_tool == kToolRuler) && beginAnnotationEdit(pane, x, y)) return 0;
      if (g_tool == kToolPan || g_tool == kToolZoom) {
        g_navDragging = true;
        g_navStartX = x;
        g_navStartY = y;
        g_navPanX = g_state.panX;
        g_navPanY = g_state.panY;
        g_navZoom = g_state.imageZoom;
        SetCapture(window);
        return 0;
      }
      // Пороговый VOI ставится одним кликом, без протяжки.
      if (g_tool == kToolThresholdVoi) {
        placeThresholdCube(pane, x, y);
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g_tool == kToolAngle) {
        const int lx = x - paneArea.left;
        const int ly = y - paneArea.top;
        if (!g_angleDraftActive || g_draft.pane != pane || g_draft.tool != kToolAngle) {
          g_draft = Annotation{};
          g_draft.pane = pane;
          g_draft.tool = kToolAngle;
          g_draft.x0 = g_draft.x1 = lx;
          g_draft.y0 = g_draft.y1 = ly;
          g_draft.screenPoints = {{static_cast<double>(lx), static_cast<double>(ly)}};
          g_angleDraftActive = true;
        } else {
          g_draft.screenPoints.push_back({static_cast<double>(lx), static_cast<double>(ly)});
          g_draft.x1 = lx;
          g_draft.y1 = ly;
          if (g_draft.screenPoints.size() >= 3) {
            Annotation annotation = g_draft;
            g_angleDraftActive = false;
            g_draft = Annotation{};
            finishAnnotation(annotation);
            g_annotations.push_back(annotation);
            selectAnnotation(static_cast<int>(g_annotations.size()) - 1);
            g_tool = kToolNone;
            g_state.sliceDirty = true;
          }
        }
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g_tool != kToolNone) {
        // Инструмент измерения: тянем отрезок/эллипс/контур/стрелку/штрих в координатах панели.
        const int lx = x - paneArea.left;
        const int ly = y - paneArea.top;
        g_draft = Annotation{};
        g_draft.pane = pane;
        g_draft.tool = g_tool;
        g_draft.x0 = g_draft.x1 = lx;
        g_draft.y0 = g_draft.y1 = ly;
        g_draft.rect = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (g_tool == kToolArea || g_tool == kToolPencil) {
          g_draft.screenPoints = {{static_cast<double>(lx), static_cast<double>(ly)}};
        }
        g_toolDragging = true;
        SetCapture(window);
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g_vol3d.visible && g_vol3d.scissorActive) {
        g_vol3d.lassoActive = true;
        const bool modInvert = ((GetKeyState(VK_SHIFT) & 0x8000) != 0) ||
                               ((GetKeyState(VK_MENU) & 0x8000) != 0);
        g_vol3d.lassoKeepInside = g_vol3d.scissorKeepInside ? !modInvert : modInvert;
        g_vol3d.lassoScreenPts.clear();
        g_vol3d.lassoScreenPts.push_back(POINT{x, y});
        SetCapture(window);
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      // В MIP/VR левая кнопка крутит камеру. В стеке и MPR — листает срезы.
      SetCapture(window);
      g_state.dragX = x;
      g_state.dragY = y;
      if (g_state.mipMode) {
        g_state.orbitDragging = true;
      } else {
        g_state.sliceDragging = true;
        g_sliceDrag = SliceDragState{};
        g_sliceDrag.startY = y;
        g_sliceDrag.pane = g_activePane;
        g_sliceDrag.viewMode = g_state.viewMode;
        g_sliceDrag.seriesUid = g_state.series.seriesInstanceUid;
        g_sliceDrag.startIndex = g_state.viewMode >= 1 && g_state.viewMode <= 3
                                     ? g_state.mprIndex
                                     : g_state.sliceIndex;
        g_sliceDrag.lastIndex = g_sliceDrag.startIndex;
        g_sliceDrag.valid = true;
      }
      return 0;
    }
    case WM_MOUSEMOVE: {
      const int mx = GET_X_LPARAM(lParam);
      const int my = GET_Y_LPARAM(lParam);
      if (isModuleResultTabActive()) {
        RECT client{};
        GetClientRect(window, &client);
        if (handleModuleResultMouseMove(mx, my, client.right - client.left,
                                        client.bottom - client.top)) {
          return 0;
        }
      }
      // t77u: hover вкладок
      {
        int tabHit = -1;
        if (g_tabs.size() > 1) {
          for (int i = 0; i < static_cast<int>(g_tabs.size()); ++i) {
            const RECT& r = g_tabs[static_cast<std::size_t>(i)].tabRect;
            if (r.right > r.left && mx >= r.left && mx < r.right && my >= r.top && my < r.bottom) {
              tabHit = i;
              break;
            }
          }
        }
        if (tabHit != g_tabHover) {
          g_tabHover = tabHit;
          InvalidateRect(window, nullptr, FALSE);
        }
      }
      // t68u/T-14: hover кнопок полоски корегистрации и 3D
      if (g_vol3d.visible) {
        const int hit = vol3dChromeHitId(mx, my);
        if (hit != g_vol3d.chromeHover) {
          g_vol3d.chromeHover = hit;
          InvalidateRect(window, nullptr, FALSE);
        }
        if ((wParam & MK_LBUTTON) == 0 && g_vol3d.chromePress >= 0) {
          g_vol3d.chromePress = -1;
          InvalidateRect(window, nullptr, FALSE);
        }
      }
      if (g_coreg.visible) {
        const int hit = coregChromeHitId(mx, my);
        if (hit != g_coreg.chromeHover) {
          g_coreg.chromeHover = hit;
          InvalidateRect(window, nullptr, FALSE);
        }
        if ((wParam & MK_LBUTTON) == 0 && g_coreg.chromePress >= 0) {
          g_coreg.chromePress = -1;
          InvalidateRect(window, nullptr, FALSE);
        }
      } else if (g_coreg.chromeHover >= 0 || g_coreg.chromePress >= 0) {
        g_coreg.chromeHover = -1;
        g_coreg.chromePress = -1;
      }
      if (g_coreg.revealDragging) {
        if ((wParam & MK_LBUTTON) == 0) {
          g_coreg.revealDragging = false;
          g_pendingCaptureRelease = true;
          return 0;
        }
        RECT client{};
        GetClientRect(window, &client);
        const RECT subArea = paneRect(g_coreg.subtractDisplayPane,
                                      client.right - client.left, client.bottom - client.top);
        const double bw = std::max(1.0, static_cast<double>(subArea.right - subArea.left));
        const double bh = std::max(1.0, static_cast<double>(subArea.bottom - subArea.top));
        g_coreg.revealNormX = std::clamp((mx - subArea.left) / bw, 0.05, 0.95);
        g_coreg.revealNormY = std::clamp((my - subArea.top) / bh, 0.05, 0.95);
        ++g_frameEpoch;
        g_allPanesDirty = true;
        g_state.sliceDirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g_coreg.manualDragging) {
        if ((wParam & MK_LBUTTON) == 0) {
          g_coreg.manualDragging = false;
          g_coreg.manualRotating = false;
          g_pendingCaptureRelease = true;
          return 0;
        }
        const int dx = mx - g_coreg.manualDragStartX;
        const int dy = my - g_coreg.manualDragStartY;
        const int vm = g_panes[g_coreg.subtractDisplayPane].viewMode;
        g_coreg.linkParams = g_coreg.manualStartParams;
        if (g_coreg.manualRotating) {
          const double deg = static_cast<double>(dx) * 0.15;
          if (vm == 2) g_coreg.linkParams.rotateYDeg += deg;
          else if (vm == 3) g_coreg.linkParams.rotateXDeg += deg;
          else g_coreg.linkParams.rotateZDeg += deg;
        } else {
          // Сдвиг в текущей плоскости в мм (учитываем zoom и масштаб окна).
          RECT client{};
          GetClientRect(window, &client);
          const RECT subArea = paneRect(g_coreg.subtractDisplayPane,
                                        client.right - client.left, client.bottom - client.top);
          const double paneSpan = std::max(
              100.0, static_cast<double>(std::min(subArea.right - subArea.left,
                                                  subArea.bottom - subArea.top)));
          const double zoom = std::max(0.25, static_cast<double>(
              g_panes[g_coreg.subtractDisplayPane].zoom > 0.0f
                  ? g_panes[g_coreg.subtractDisplayPane].zoom
                  : 1.0f));
          const double fovMm = !g_coreg.fixedGrid.empty()
                                   ? std::max(80.0, g_coreg.fixedGrid.width *
                                                        std::max(0.3, g_coreg.fixedGrid.spacingX))
                                   : 250.0;
          const double mmPerPx = fovMm / (paneSpan * zoom);
          // Знак: двигаем B в направлении курсора (fixed->moving имеет обратный знак).
          if (vm == 2) {  // Coronal: u=X, v=-Z
            g_coreg.linkParams.translateX -= dx * mmPerPx;
            g_coreg.linkParams.translateZ += dy * mmPerPx;
          } else if (vm == 3) {  // Sagittal: u=Y, v=-Z
            g_coreg.linkParams.translateY -= dx * mmPerPx;
            g_coreg.linkParams.translateZ += dy * mmPerPx;
          } else {  // Axial: u=X, v=Y
            g_coreg.linkParams.translateX -= dx * mmPerPx;
            g_coreg.linkParams.translateY -= dy * mmPerPx;
          }
        }
        wchar_t sb[128];
        swprintf(sb, 128, L"Серия B смещена вручную · Δ %.1f/%.1f/%.1f мм · ∠ %.1f/%.1f/%.1f°",
                 g_coreg.linkParams.translateX, g_coreg.linkParams.translateY,
                 g_coreg.linkParams.translateZ, g_coreg.linkParams.rotateXDeg,
                 g_coreg.linkParams.rotateYDeg, g_coreg.linkParams.rotateZDeg);
        g_coreg.status = sb;
        ++g_frameEpoch;
        g_allPanesDirty = true;
        g_state.sliceDirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g_scrollbarDragPane >= 0) {
        if ((wParam & MK_LBUTTON) == 0) {
          g_scrollbarDragPane = -1;
          g_pendingCaptureRelease = true;
          return 0;
        }
        RECT client{};
        GetClientRect(window, &client);
        scrollPaneToY(g_scrollbarDragPane, my, client.right - client.left,
                      client.bottom - client.top);
        return 0;
      }
      if (g_toolsPanel.visible && (g_toolsPanel.draggingParamScroll || g_toolsPanel.draggingParadigmScroll)) {
        if ((wParam & MK_LBUTTON) == 0) {
          g_toolsPanel.draggingParamScroll = false;
          g_toolsPanel.draggingParadigmScroll = false;
          g_pendingCaptureRelease = true;
          return 0;
        }
        if (toolsPanelParamScrollDrag(my)) return 0;
      }
      if (g_toolsPanel.visible) {
        // Подсказки иконок шапки панели «Модули».
        const POINT pt{mx, my};
        const bool overFolder = PtInRect(&g_toolsPanel.modulesDirRect, pt) != FALSE;
        const bool overResult = PtInRect(&g_toolsPanel.openResultRect, pt) != FALSE;
        const bool overInstFolder = PtInRect(&g_toolsPanel.installFolderRect, pt) != FALSE;
        const bool overInstZip = PtInRect(&g_toolsPanel.installZipRect, pt) != FALSE;
        const bool overUninstall =
            (g_toolsPanel.uninstallRect.right > g_toolsPanel.uninstallRect.left) &&
            (PtInRect(&g_toolsPanel.uninstallRect, pt) != FALSE);
        const bool overInstall = PtInRect(&g_toolsPanel.installRect, pt) != FALSE;
        if (g_toolsPanel.tipX != mx || g_toolsPanel.tipY != my) {
          g_toolsPanel.tipX = mx;
          g_toolsPanel.tipY = my;
          InvalidateRect(window, nullptr, FALSE);
        }
        if (overFolder != g_toolsPanel.modulesDirHover ||
            overResult != g_toolsPanel.openResultHover ||
            overInstFolder != g_toolsPanel.installFolderHover ||
            overInstZip != g_toolsPanel.installZipHover ||
            overUninstall != g_toolsPanel.uninstallHover ||
            overInstall != g_toolsPanel.installHover) {
          g_toolsPanel.modulesDirHover = overFolder;
          g_toolsPanel.openResultHover = overResult;
          g_toolsPanel.installFolderHover = overInstFolder;
          g_toolsPanel.installZipHover = overInstZip;
          g_toolsPanel.uninstallHover = overUninstall;
          g_toolsPanel.installHover = overInstall;
          InvalidateRect(window, nullptr, FALSE);
        }
        if ((wParam & MK_LBUTTON) == 0 && g_toolsPanel.chromePress != 0) {
          g_toolsPanel.chromePress = 0;
          InvalidateRect(window, nullptr, FALSE);
        }
      } else if (g_toolsPanel.modulesDirHover || g_toolsPanel.openResultHover ||
                 g_toolsPanel.installFolderHover || g_toolsPanel.installZipHover ||
                 g_toolsPanel.uninstallHover || g_toolsPanel.installHover ||
                 g_toolsPanel.chromePress != 0) {
        g_toolsPanel.modulesDirHover = false;
        g_toolsPanel.openResultHover = false;
        g_toolsPanel.installFolderHover = false;
        g_toolsPanel.installZipHover = false;
        g_toolsPanel.uninstallHover = false;
        g_toolsPanel.installHover = false;
        g_toolsPanel.chromePress = 0;
      }
      if (uiMenuHover(mx, my)) return 0;
      if (g_fusionScaleDrag.active) {
        // Кнопку отпустили, а WM_MBUTTONUP не пришёл (под Wine синтетические
        // сообщения так и теряли конец протяжки): заканчиваем её по флагам
        // кнопок в самом WM_MOUSEMOVE.
        if ((wParam & MK_MBUTTON) == 0) {
          g_fusionScaleDrag = FusionScaleDrag{};
          g_pendingCaptureRelease = true;
          return 0;
        }
        // Протяжка вверх поднимает окно, вниз — опускает. Тянем в единицах
        // значений (полный диапазон шкалы — примерно за 160 px), а процентили
        // пересчитываем: у верхнего края распределения шаг в процентилях
        // давал скачки яркости. Ctrl+протяжка — расширяет/сужает окно.
        const int dy = my - g_fusionScaleDrag.startY;
        const double valueShift =
            -static_cast<double>(dy) * g_fusionScaleDrag.spanValue / 160.0;
        double lowValue = g_fusionScaleDrag.lowValue + valueShift;
        double highValue = g_fusionScaleDrag.highValue + valueShift;
        if (g_fusionScaleDrag.widen) {
          lowValue = g_fusionScaleDrag.lowValue - valueShift;
          highValue = g_fusionScaleDrag.highValue + valueShift;
        }
        double low = pet::fusionPercentileOfValue(g_state.fusionVolume, lowValue);
        double high = pet::fusionPercentileOfValue(g_state.fusionVolume, highValue);
        low = std::clamp(low, 0.0, 90.0);
        high = std::clamp(high, low + 5.0, 100.0);
        g_state.fusionParams.lowPercentile = low;
        g_state.fusionParams.highPercentile = high;
        g_frameEpoch++;
        g_allPanesDirty = true;
        g_state.sliceDirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g_seriesPanel.drag >= 0) {
        const int px = GET_X_LPARAM(lParam);
        const int py = GET_Y_LPARAM(lParam);
        g_seriesPanel.dragPos = POINT{px, py};
        if (std::abs(px - g_seriesPanel.dragFrom.x) > 4 ||
            std::abs(py - g_seriesPanel.dragFrom.y) > 4) {
          g_seriesPanel.dragMoved = true;
        }
        g_seriesPanel.hover = seriesPanelRowAt(px, py);
        g_state.sliceDirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (!g_state.windowDragging && !g_state.sliceDragging && !g_state.orbitDragging &&
          !g_toolDragging && !g_handle.active) {
        const int hx = GET_X_LPARAM(lParam);
        const int hy = GET_Y_LPARAM(lParam);
        const int row = seriesPanelHit(hx, hy) ? seriesPanelRowAt(hx, hy) : -1;
        if (row != g_seriesPanel.hover) {
          g_seriesPanel.hover = row;
          InvalidateRect(window, nullptr, FALSE);
        }
      }
      // Подсветка кнопки под курсором. Панель перерисуется сама: её подпись
      // включает номер подсвеченной кнопки.
      if (g_handle.active) {
        dragThresholdHandle(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        return 0;
      }
      if (g_annotationEdit.active) {
        updateAnnotationEdit(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        return 0;
      }
      if (g_cursorDragging) {
        placeCursor3d(g_annotationEdit.pane >= 0 ? g_annotationEdit.pane : g_activePane,
                      GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        return 0;
      }
      if (g_vol3d.visible && g_vol3d.lassoActive) {
        const int lx = GET_X_LPARAM(lParam);
        const int ly = GET_Y_LPARAM(lParam);
        if (g_vol3d.lassoScreenPts.empty() ||
            std::abs(lx - g_vol3d.lassoScreenPts.back().x) +
                std::abs(ly - g_vol3d.lassoScreenPts.back().y) >= 3) {
          g_vol3d.lassoScreenPts.push_back(POINT{lx, ly});
          InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
      }
      if (g_navDragging) {
        RECT client{};
        GetClientRect(window, &client);
        const double w = static_cast<double>(std::max<LONG>(client.right - client.left, 1));
        const double h = static_cast<double>(std::max<LONG>(client.bottom - client.top, 1));
        const int x = GET_X_LPARAM(lParam);
        const int y = GET_Y_LPARAM(lParam);
        // ПКМ всегда зум, даже если выбран инструмент перемещения.
        if (g_tool == kToolPan && !g_rbuttonZoom) {
          applyPanZoom(std::clamp(static_cast<float>(g_navPanX + (x - g_navStartX) / w),
                                  -1.5f, 1.5f),
                       std::clamp(static_cast<float>(g_navPanY + (y - g_navStartY) / h),
                                  -1.5f, 1.5f),
                       g_state.imageZoom);
        } else if (g_vol3d.visible || g_state.mipMode) {
          // 3D zoom: adjust raymarch camera mipZoom so zoomed-in VR stays razor-sharp!
          g_state.mipZoom = std::clamp(
              g_vol3d.navStartMipZoom * std::exp((g_navStartY - y) / 180.0), 0.35, 8.0);
          g_state.imageZoom = 1.0f;
          if (g_vol3d.visible) g_vol3d.interacting = true;
          g_state.sliceDirty = true;
          InvalidateRect(window, nullptr, FALSE);
        } else {
          applyPanZoom(g_state.panX, g_state.panY,
                       std::clamp(g_navZoom * static_cast<float>(std::exp((g_navStartY - y) / 180.0)),
                                  0.35f, 8.0f));
        }
        return 0;
      }
      if (g_layoutPopup.visible) {
        const int hx = GET_X_LPARAM(lParam);
        const int hy = GET_Y_LPARAM(lParam);
        int hover = -1;
        POINT point{hx, hy};
        for (int i = 0; i < 9; ++i) {
          if (PtInRect(&g_layoutPopup.cells[i], point) != FALSE) hover = i;
        }
        if (hover != g_layoutPopup.hover) {
          g_layoutPopup.hover = hover;
          InvalidateRect(window, nullptr, FALSE);
        }
      }
      if (g_angleDraftActive && g_draft.tool == kToolAngle) {
        const int pane = g_draft.pane;
        RECT client{};
        GetClientRect(window, &client);
        const RECT paneArea = paneRect(pane, client.right - client.left, client.bottom - client.top);
        g_draft.x1 = std::clamp(static_cast<int>(GET_X_LPARAM(lParam) - paneArea.left), 0,
                                static_cast<int>(paneArea.right - paneArea.left));
        g_draft.y1 = std::clamp(static_cast<int>(GET_Y_LPARAM(lParam) - paneArea.top), 0,
                                static_cast<int>(paneArea.bottom - paneArea.top));
        InvalidateRect(window, nullptr, FALSE);
      }
      if (g_toolDragging) {
        const int pane = g_draft.pane;
        RECT client{};
        GetClientRect(window, &client);
        const RECT paneArea = paneRect(pane, client.right - client.left, client.bottom - client.top);
        g_draft.x1 = std::clamp(static_cast<int>(GET_X_LPARAM(lParam) - paneArea.left), 0,
                                static_cast<int>(paneArea.right - paneArea.left));
        g_draft.y1 = std::clamp(static_cast<int>(GET_Y_LPARAM(lParam) - paneArea.top), 0,
                                static_cast<int>(paneArea.bottom - paneArea.top));
        if (g_draft.tool == kToolArea || g_draft.tool == kToolPencil) {
          const pet::Point2D cand{static_cast<double>(g_draft.x1), static_cast<double>(g_draft.y1)};
          if (pet::shouldAppendStrokePoint(g_draft.screenPoints, cand, 1.5)) {
            g_draft.screenPoints.push_back(cand);
          }
        }
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (!g_state.windowDragging && !g_state.sliceDragging && !g_state.orbitDragging) {
        const int x = GET_X_LPARAM(lParam);
        const int y = GET_Y_LPARAM(lParam);
        int hover = -1;
        if (y >= 0 && y < kPanelHeight) {
          POINT point{x, y};
          for (int i = 0; i < kActionCount; ++i) {
            if (PtInRect(&g_panelButtons[i].rect, point)) hover = i;
          }
        }
        if (hover != g_state.panelHover) {
          g_state.panelHover = hover;
          g_state.panelSignature.clear();
          InvalidateRect(window, nullptr, FALSE);
        } else {
          g_state.panelHover = hover;
        }
      }
      if (g_state.windowDragging && g_coreg.subtractWlDrag) {
        const int dx = GET_X_LPARAM(lParam) - g_state.dragX;
        const int dy = GET_Y_LPARAM(lParam) - g_state.dragY;
        // Вправо — шире шкала Δ (менее чувствительно), вверх — выше порог шума.
        g_coreg.subtractRange =
            std::clamp(g_coreg.subtractDragRange * std::exp(static_cast<double>(dx) / 180.0),
                       0.15, 8.0);
        g_coreg.subtractThreshold =
            std::clamp(g_coreg.subtractDragThreshold - static_cast<double>(dy) / 500.0, 0.0, 0.6);
        wchar_t buf[128];
        swprintf(buf, 128, L"● Вычитание · шкала Δ ×%.2f · порог %d%%", g_coreg.subtractRange,
                 static_cast<int>(std::lround(g_coreg.subtractThreshold * 100.0)));
        g_coreg.status = buf;
        ++g_frameEpoch;
        g_allPanesDirty = true;
        g_state.sliceDirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g_state.windowDragging) {
        const int dx = GET_X_LPARAM(lParam) - g_state.dragX;
        const int dy = GET_Y_LPARAM(lParam) - g_state.dragY;
        const float factor = std::exp(static_cast<float>(dx) / 140.0f);
        g_state.windowWidth = std::clamp(g_state.dragWindowWidth * factor, 1.0f, 1.0e7f);
        g_state.windowLevel =
            g_state.dragWindowLevel + static_cast<float>(dy) * g_state.windowWidth / 400.0f;
        g_state.sliceDirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g_state.orbitDragging) {
        const int x = GET_X_LPARAM(lParam);
        const int y = GET_Y_LPARAM(lParam);
        const int dx = x - g_state.dragX;
        const int dy = y - g_state.dragY;
        if (dx != 0 || dy != 0) {
          g_state.mipYaw += static_cast<double>(dx) * 0.4;
          g_state.mipPitch =
              std::clamp(g_state.mipPitch - static_cast<double>(dy) * 0.4, -89.0, 89.0);
          if (g_vol3d.visible) g_vol3d.interacting = true;
          g_state.dragX = x;
          g_state.dragY = y;
          g_state.sliceDirty = true;
          InvalidateRect(window, nullptr, FALSE);
        }
        return 0;
      }
      if (g_state.sliceDragging) {
        // Скорость зависит от длины серии: половина высоты окна проходит
        // длинный стек. Считаем от начала протяжки, без накопления ошибок.
        const int y = GET_Y_LPARAM(lParam);
        const bool mpr = g_state.viewMode >= 1 && g_state.viewMode <= 3;
        const int count = mpr ? mprSliceCount() : g_state.sliceCount;
        const int current = mpr ? g_state.mprIndex : g_state.sliceIndex;
        auto rebase = [&](int index) {
          g_sliceDrag.startY = y;
          g_sliceDrag.startIndex = index;
          g_sliceDrag.lastIndex = index;
          g_sliceDrag.pane = g_activePane;
          g_sliceDrag.viewMode = g_state.viewMode;
          g_sliceDrag.seriesUid = g_state.series.seriesInstanceUid;
          g_sliceDrag.valid = true;
        };
        if (!g_sliceDrag.valid || g_sliceDrag.pane != g_activePane ||
            g_sliceDrag.viewMode != g_state.viewMode ||
            g_sliceDrag.seriesUid != g_state.series.seriesInstanceUid ||
            g_sliceDrag.lastIndex != current) {
          rebase(current);
          return 0;
        }
        if (count > 1 && !g_state.mipMode) {
          RECT client{};
          GetClientRect(window, &client);
          const RECT area = paneRect(std::clamp(g_activePane, 0, kMaxPanes - 1),
                                     client.right - client.left, client.bottom - client.top);
          const int offset = pet::dragScrollOffset(y - g_sliceDrag.startY, count,
                                                   static_cast<int>(area.bottom - area.top));
          const int raw = g_sliceDrag.startIndex + offset;
          const int target = std::clamp(raw, 0, count - 1);
          if (target != current) {
            step(target - current);
            g_state.sliceDirty = true;
            InvalidateRect(window, nullptr, FALSE);
          }
          const int actual = mpr ? g_state.mprIndex : g_state.sliceIndex;
          g_sliceDrag.lastIndex = actual;
          // У края переносим точку отсчёта: обратное движение сразу листает назад.
          if (raw != target) rebase(actual);
        }
        return 0;
      }
      return 0;
    }
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
    case WM_CAPTURECHANGED:
      if (message == WM_LBUTTONUP || message == WM_CAPTURECHANGED) {
        if (g_toolsPanel.draggingParamScroll || g_toolsPanel.draggingParadigmScroll) {
          g_toolsPanel.draggingParamScroll = false;
          g_toolsPanel.draggingParadigmScroll = false;
          if (message == WM_LBUTTONUP) return 0;
        }
        if (handleModuleResultMouseUp()) return 0;
        const int upX = message == WM_LBUTTONUP ? GET_X_LPARAM(lParam) : -1;
        const int upY = message == WM_LBUTTONUP ? GET_Y_LPARAM(lParam) : -1;
        // Panel toolbar: fire action if released on same button.
        if (g_state.panelPress >= 0) {
          const int pressed = g_state.panelPress;
          g_state.panelPress = -1;
          g_state.panelSignature.clear();
          if (message == WM_LBUTTONUP && pressed >= 0 && pressed < kActionCount) {
            POINT pt{upX, upY};
            if (PtInRect(&g_panelButtons[pressed].rect, pt)) {
              performAction(g_panelButtons[pressed].action);
            }
          }
          InvalidateRect(window, nullptr, FALSE);
          UpdateWindow(window);
          if (message == WM_LBUTTONUP && GetCapture() == window) ReleaseCapture();
        }
        if (g_coreg.revealDragging) {
          g_coreg.revealDragging = false;
          if (message == WM_LBUTTONUP && GetCapture() == window) ReleaseCapture();
          InvalidateRect(window, nullptr, FALSE);
        }
        if (g_coreg.manualDragging) {
          g_coreg.manualDragging = false;
          g_coreg.manualRotating = false;
          if (message == WM_LBUTTONUP && GetCapture() == window) ReleaseCapture();
          if (g_coreg.neighborReady && !g_coreg.fixedGrid.empty() && !g_coreg.movingGrid.empty()) {
            pet::resampleOntoRigid(g_coreg.movingGrid, g_coreg.fixedGrid, g_coreg.linkParams,
                                   g_coreg.aligned);
          }
          ++g_frameEpoch;
          g_allPanesDirty = true;
          g_state.sliceDirty = true;
          InvalidateRect(window, nullptr, FALSE);
        }
        if (g_coreg.chromePress >= 0) {
          const int pressed = g_coreg.chromePress;
          g_coreg.chromePress = -1;
          if (message == WM_LBUTTONUP && coregChromeHitId(upX, upY) == pressed) {
            handleCoregPanelClick(upX, upY);
          }
          InvalidateRect(window, nullptr, FALSE);
          UpdateWindow(window);
          if (message == WM_LBUTTONUP && GetCapture() == window) ReleaseCapture();
        }
        if (g_vol3d.chromePress >= 0) {
          const int pressed = g_vol3d.chromePress;
          g_vol3d.chromePress = -1;
          if (message == WM_LBUTTONUP && vol3dChromeHitId(upX, upY) == pressed) {
            // handleVol3dPanelClick clears chromePress itself; already cleared.
            const int saved = g_vol3d.chromePress;
            (void)saved;
            // Re-set briefly so handle can run by id — call logic directly:
            handleVol3dPanelClick(upX, upY);
          }
          InvalidateRect(window, nullptr, FALSE);
          UpdateWindow(window);
          if (message == WM_LBUTTONUP && GetCapture() == window) ReleaseCapture();
        }
        if (g_tabPress >= 0) {
          const int pressed = g_tabPress;
          g_tabPress = -1;
          if (message == WM_LBUTTONUP) handleWorkspaceTabClick(upX, upY);
          else InvalidateRect(window, nullptr, FALSE);
          (void)pressed;
        }
        if (g_vol3d.visible && g_vol3d.lassoActive &&
            (message == WM_LBUTTONUP || message == WM_RBUTTONUP || message == WM_CAPTURECHANGED)) {
          const bool commit = (message == WM_LBUTTONUP || message == WM_RBUTTONUP) &&
                              g_vol3d.lassoScreenPts.size() >= 3;
          if (commit) vol3dApplyLassoCut(window);
          g_vol3d.lassoActive = false;
          g_vol3d.lassoScreenPts.clear();
          if (GetCapture() == window) ReleaseCapture();
          InvalidateRect(window, nullptr, FALSE);
          return 0;
        }
        if (g_vol3d.visible && g_vol3d.interacting) {
          g_vol3d.interacting = false;
          g_state.sliceDirty = true;
          g_allPanesDirty = true;
          InvalidateRect(window, nullptr, FALSE);
        }
      }
      if (g_scrollbarDragPane >= 0 &&
          (message == WM_LBUTTONUP || message == WM_CAPTURECHANGED)) {
        g_scrollbarDragPane = -1;
        if (message == WM_LBUTTONUP && GetCapture() == window) ReleaseCapture();
        return 0;
      }
      if (message == WM_CAPTURECHANGED ||
          (message == WM_MBUTTONUP && g_fusionScaleDrag.active)) {
        g_fusionScaleDrag = FusionScaleDrag{};
        if (message == WM_MBUTTONUP) g_pendingCaptureRelease = true;
      }
      if (g_seriesPanel.drag >= 0 &&
          (message == WM_LBUTTONUP || message == WM_CAPTURECHANGED)) {
        const int index = g_seriesPanel.drag;
        const POINT drop = message == WM_LBUTTONUP
                               ? POINT{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}
                               : g_seriesPanel.dragPos;
        const bool moved = g_seriesPanel.dragMoved;
        g_seriesPanel.drag = -1;
        g_seriesPanel.dragMoved = false;
        g_seriesPanel.hover = -1;
        if (GetCapture() == window) ReleaseCapture();
        if (g_activeTab != 0) {
          // Модульная вкладка: серии только через setup-бар, не drag-and-drop.
        } else if (moved && !seriesPanelHit(drop.x, drop.y) && paneAt(drop.x, drop.y) >= 0) {
          // Перенос на кадр меняет серию только в этом кадре. Раньше здесь
          // вызывалась applySeriesSelection → openSeries → общая серия на все
          // панели, и перетаскивание «открывало во все окна».
          {
            const int target = paneAt(drop.x, drop.y);
            if (target >= 0) applySeriesToPane(index, target);
          }
        } else if (!moved) {
          applySeriesToPane(index, g_activePane);
        }
        g_state.sliceDirty = true;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
      }
      if (g_toolDragging && (message == WM_LBUTTONUP || message == WM_CAPTURECHANGED)) {
        g_toolDragging = false;
        Annotation annotation = g_draft;
        bool accept = false;
        if (annotation.tool == kToolArea) {
          accept = annotation.screenPoints.size() >= 3;
        } else if (annotation.tool == kToolPencil) {
          accept = annotation.screenPoints.size() >= 2;
        } else {
          accept = std::abs(annotation.x1 - annotation.x0) > 3 ||
                   std::abs(annotation.y1 - annotation.y0) > 3;
        }
        if (accept) {
          finishAnnotation(annotation);
          g_annotations.push_back(annotation);
          selectAnnotation(static_cast<int>(g_annotations.size()) - 1);
        }
        if (g_tool == kToolRuler || g_tool == kToolRoi || g_tool == kToolVoi ||
            g_tool == kToolArea || g_tool == kToolArrow) {
          g_tool = kToolNone;   // одно измерение за раз, дальше — выбор мышью
        }
        g_draft = Annotation{};
        g_state.sliceDirty = true;
        InvalidateRect(window, nullptr, FALSE);
      }
      if (g_handle.active) finishThresholdHandle();
      endAnnotationEdit();
      if (g_cursorDragging) {
        // 3D-курсор живёт только во время протяжки: отпустили кнопку — крест
        // гаснет, а не остаётся на срезе и не ездит за листанием.
        g_cursor3d.visible = false;
        g_state.sliceDirty = true;
        InvalidateRect(window, nullptr, FALSE);
      }
      g_cursorDragging = false;
      if (g_cursor3dOsHidden || g_tool == kToolCursor3d) applyCursor3dPointer(window);
      if (message == WM_RBUTTONUP && g_rbuttonZoom) {
        const int rx = GET_X_LPARAM(lParam);
        const int ry = GET_Y_LPARAM(lParam);
        if (std::abs(rx - g_navStartX) <= 3 && std::abs(ry - g_navStartY) <= 3) {
          const int pane = paneAt(rx, ry);
          if (pane >= 0) {
            RECT client{};
            GetClientRect(window, &client);
            const PlaneView view = planeViewOf(pane, client.right - client.left,
                                               client.bottom - client.top);
            for (int i = static_cast<int>(g_annotations.size()) - 1; i >= 0; --i) {
              if (annotationHit(g_annotations[static_cast<std::size_t>(i)], pane, view, rx, ry)) {
                selectAnnotation(i);
                deleteSelectedAnnotation();
                break;
              }
            }
          }
        }
      }
      g_navDragging = false;
      g_rbuttonZoom = false;
      if (g_coreg.subtractWlDrag) {
        g_coreg.subtractWlDrag = false;
        g_coreg.subtractHud = false;
        InvalidateRect(window, nullptr, FALSE);
      }
      g_state.windowDragging = false;
      g_state.sliceDragging = false;
      g_state.orbitDragging = false;
      if (GetCapture() == window) ReleaseCapture();
      return 0;
    case WM_KEYDOWN:
      // Пока в форме ПАКС правится поле, все клавиши принадлежат тексту:
      // иначе Backspace стирал измерение, а буквы переключали режимы.
      if (g_pacsPanel.visible && g_pacsPanel.editing) {
        if (wParam == VK_ESCAPE) {
          g_pacsPanel.editing = false;
          g_state.sliceDirty = true;
          InvalidateRect(window, nullptr, FALSE);
        }
        return 0;   // текст приходит отдельным WM_CHAR
      }
      if (handleModuleResultKeyDown(wParam)) return 0;
      // Цифры — навигация по режимам: снимаем инструмент и форсируем кадр,
      // иначе MPR открывался поверх кэшированного MIP.
      if (wParam >= '0' && wParam <= '5') {
        g_tool = kToolNone;
        g_toolDragging = false;
        g_draft = Annotation{};
        g_state.sliceDirty = true;
      }
      switch (wParam) {
        case VK_UP:
          if (g_state.mipMode) {
            g_state.mipPitch = std::clamp(g_state.mipPitch + 10.0, -89.0, 89.0);
            g_state.sliceDirty = true;
            return 0;
          }
          step(-1);
          return 0;
        case VK_PRIOR:
          if (g_state.mipMode && g_state.viewMode == 4) {
            scrollSlab(-1);
            return 0;
          }
          step(-1);
          return 0;
        case VK_DOWN:
          if (g_state.mipMode) {
            g_state.mipPitch = std::clamp(g_state.mipPitch - 10.0, -89.0, 89.0);
            g_state.sliceDirty = true;
            return 0;
          }
          step(1);
          return 0;
        case VK_NEXT:
          if (g_state.mipMode && g_state.viewMode == 4) {
            scrollSlab(1);
            return 0;
          }
          step(1);
          return 0;
        case VK_HOME:
          g_state.sliceIndex = 0;
          g_state.sliceDirty = true;
          return 0;
        case VK_END:
          g_state.sliceIndex = std::max(g_state.sliceCount - 1, 0);
          g_state.sliceDirty = true;
          return 0;
        case VK_ADD:
        case VK_OEM_PLUS:
          g_state.windowWidth = std::min(g_state.windowWidth * 1.15f, 1.0e7f);
          g_state.sliceDirty = true;
          return 0;
        case VK_SUBTRACT:
        case VK_OEM_MINUS:
          g_state.windowWidth = std::max(g_state.windowWidth / 1.15f, 1.0f);
          g_state.sliceDirty = true;
          return 0;
        case VK_RIGHT:
          if (g_state.mipMode) {
            g_state.mipYaw += 10.0;
            g_state.sliceDirty = true;
            return 0;
          }
          g_state.windowLevel += 10.0f;
          return 0;
        case VK_LEFT:
          if (g_state.mipMode) {
            g_state.mipYaw -= 10.0;
            g_state.sliceDirty = true;
            return 0;
          }
          g_state.windowLevel -= 10.0f;
          return 0;
        case '1':
        case '2':
          if (g_vol3d.visible) return 0;  // t79u: плоскости недоступны в 3D
          if (g_state.series.color) return 0;   // MPR строится по HU
          leaveProjection();
          g_state.viewMode = static_cast<int>(wParam - '0');
          g_state.mprIndex = mprSliceCount() / 2;
          syncModuleSideBySideView();
          return 0;
        case '3':
        case '4':
        case '5':
        case '6':
        case '7': {
          // 3–7 — пресеты окна КТ (как в RadiAnt). Прежние 3/4/5 (сагиттальная
          // MPR, 3D MPR, VR) остались на Shift+3 / Shift+4 / Shift+5.
          const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
          if (shift && wParam == '3') {
            if (g_vol3d.visible) return 0;  // t79u
            if (g_state.series.color) return 0;
            leaveProjection();
            g_state.viewMode = 3;
            g_state.mprIndex = mprSliceCount() / 2;
            syncModuleSideBySideView();
            return 0;
          }
          if (shift && wParam == '4') {
            mpr3d::open(g_state.window);
            return 0;
          }
          if (shift && wParam == '5') {
            enterProjection(5);
            return 0;
          }
          applyCtWindowPreset(static_cast<int>(wParam));
          return 0;
        }
        case 'F':
          if (g_state.fusionLoaded) {
            setFusionVisible(!g_state.fusionVisible);
            return 0;
          }
          if (!g_state.series.color) {
            const std::wstring path = openDialog(window);
            if (!path.empty()) {
              std::string fusionError;
              if (loadFusionSeries(path, fusionError)) {
                g_state.sliceDirty = true;
              } else {
                showWarning(window, fusionError, L"Aegleum: фьюжн");
              }
            }
          }
          return 0;
        case 'R':
          // t78u: возврат ЛКМ в режим вращения 3D (сброс Pan/Zoom/измерений).
          if (g_vol3d.visible || g_state.mipMode) {
            g_tool = kToolNone;
            g_vol3d.status = L"Режим вращения 3D (R)";
            InvalidateRect(window, nullptr, FALSE);
            return 0;
          }
          break;
        case 'L':
          // Линейка (раньше L открывала раскладку — теперь только кнопка панели).
          setMeasurementTool(kToolRuler);
          return 0;
        case 'M':
          // Перемещение / pan (раньше M циклила инструменты измерения).
          performAction(kActionPan);
          return 0;
        case 'Q':
          // 3D-курсор (раньше X; X оставляем как синоним ниже).
          performAction(kActionCursor3d);
          return 0;
        case 'E':
          setMeasurementTool(kToolRoi);  // эллипс / ROI
          return 0;
        case 'V':
          // Пороговый VOI (раньше V = pan).
          setMeasurementTool(kToolThresholdVoi);
          return 0;
        case 'Z':
          if (g_vol3d.visible && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            if ((GetKeyState(VK_SHIFT) & 0x8000) != 0) vol3dRedoCut();
            else vol3dUndoCut();
            return 0;
          }
          performAction(kActionZoom);
          return 0;
        case 'X':
          if (g_vol3d.visible) {
            g_vol3d.scissorActive = !g_vol3d.scissorActive;
            g_vol3d.lassoActive = false;
            g_vol3d.lassoScreenPts.clear();
            g_vol3d.status = g_vol3d.scissorActive
                                 ? L"3D-ножницы: ЛКМ — отрезать, ПКМ/Shift — оставить внутри"
                                 : L"Режим вращения 3D (R)";
            InvalidateRect(window, nullptr, FALSE);
            return 0;
          }
          // Старый хоткей 3D-курсора: оставлен, чтобы не ломать привычку.
          performAction(kActionCursor3d);
          return 0;
        case 'Y':
          if (g_vol3d.visible && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            vol3dRedoCut();
            return 0;
          }
          performAction(kActionSync);
          return 0;
        case 'K':
          performAction(kActionPacs);
          return 0;
        case 'I':
          performAction(kActionTools);
          return 0;
        case 'U':
          cycleSuvMode();
          return 0;
        case 'T':
          // Запасной хоткей порогового VOI (основной теперь V).
          g_tool = g_tool == kToolThresholdVoi ? kToolNone : kToolThresholdVoi;
          g_state.sliceDirty = true;
          return 0;
        case 'J':
          // Указать воксель с максимумом активного порогового VOI.
          if (g_threshold.valid && g_threshold.hasMax) {
            jumpThresholdToMax();
          }
          return 0;
        case 'B':
          // Вернуть ЛКМ на листание срезов (сброс инструмента / стек).
          performAction(kActionStack);
          return 0;
        case VK_F11:
          toggleDisplayInvert();
          return 0;
        case VK_F2:
          // MPR 3D-окно.
          performAction(kActionMip);
          return 0;
        case VK_F4: {
          // TAC: кривая время–активность в точке 3D-курсора по 4D NIfTI.
          if (niftiFrameCount() <= 1) {
            showWarning(window, "нужен открытый 4D NIfTI (несколько кадров)",
                        L"Aegleum: TAC");
            return 0;
          }
          if (!g_cursor3d.visible) {
            showWarning(window, "поставьте 3D-курсор (X) в точку интереса",
                        L"Aegleum: TAC");
            return 0;
          }
          std::vector<std::pair<double, double>> curve;
          if (!niftiFillTacAtMm(g_cursor3d.mm, curve)) {
            showWarning(window, "точка курсора вне объёма NIfTI",
                        L"Aegleum: TAC");
            return 0;
          }
          g_toolsCurve = std::move(curve);
          g_toolsCurveLabel = L"TAC @ cursor";
          if (!g_toolsPanel.visible) toggleToolsPanel();
          setToolsStatus("TAC: " + std::to_string(g_toolsCurve.size()) + " точек (F4)");
          toolsAddResult(L"curve: TAC " + std::to_wstring(g_toolsCurve.size()) + L" точек");
          g_state.sliceDirty = true;
          InvalidateRect(window, nullptr, FALSE);
          return 0;
        }
        case VK_OEM_5:   // backslash
        {
          const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
          const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
          if (ctrl && shift) {
            executeMenuCommand(kMenuTransformReset);
            return 0;
          }
          break;
        }
        case VK_OEM_4:   // [
        case VK_OEM_6:   // ]
        {
          const bool up = wParam == VK_OEM_6;
          const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
          const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
          if (ctrl) {
            if (shift) {
              executeMenuCommand(up ? kMenuTransformFlipV : kMenuTransformFlipH);
            } else {
              executeMenuCommand(up ? kMenuTransformCw : kMenuTransformCcw);
            }
            return 0;
          }
          const bool fusionWindow = g_state.fusionVisible && g_state.fusionLoaded &&
                                    g_threshold.valid == false;
          if (fusionWindow && (shift || ctrl || g_tool == kToolNone)) {
            pet::FusionParams& params = g_state.fusionParams;
            // Шаг — 2 % текущего диапазона шкалы в её единицах: изменение
            // одинаково заметно в любой части распределения. Раньше шаг был
            // 0.75 процентиля, а у верхнего края шкалы это прыжок на
            // несколько процентов яркости — порог «дёргался».
            const pet::FusionWindow fusionRange =
                pet::fusionWindowFor(g_state.fusionVolume, params);
            const double span = fusionRange.high - fusionRange.low;
            if (span > 0.0) {
              const double delta = (up ? 1.0 : -1.0) * span * 0.02;
              if (ctrl) {
                params.thresholdPercentile = std::clamp(
                    pet::fusionPercentileOfValue(g_state.fusionVolume, fusionRange.threshold + delta),
                    0.0, 95.0);
              } else if (shift) {
                double high = std::clamp(
                    pet::fusionPercentileOfValue(g_state.fusionVolume, fusionRange.high + delta),
                    50.0, 99.99);
                if (high <= params.lowPercentile + 5.0) high = params.lowPercentile + 5.0;
                params.highPercentile = high;
              } else {
                double low = std::clamp(
                    pet::fusionPercentileOfValue(g_state.fusionVolume, fusionRange.low + delta),
                    0.0, 90.0);
                if (params.highPercentile <= low + 5.0) low = params.highPercentile - 5.0;
                params.lowPercentile = low;
              }
            }
            ++g_frameEpoch;
            g_state.sliceDirty = true;
            for (int i = 0; i < kMaxPanes; ++i) g_paneDirty[i] = true;
            InvalidateRect(window, nullptr, FALSE);
            return 0;
          }
          adjustThreshold(up ? 5 : -5);
          return 0;
        }
        case 'S':
          // 3D-сфера / VOI (раньше S открывала панель серий — теперь кнопка панели).
          setMeasurementTool(kToolVoi);
          return 0;
        case 'H':
          // Гистограмма относится к последнему измерению на активной панели.
          // Если измерений нет, переключатель всё равно запоминается: он
          // сработает, как только появится ROI.
          g_state.histogramVisible = !g_state.histogramVisible;
          g_state.sliceDirty = true;
          return 0;
        case VK_DELETE:
        case VK_BACK:
          // Выделенное измерение — удаляем только его; если ничего не выделено,
          // остаётся прежняя очистка измерений активной панели.
          if (g_selectedAnnotation >= 0) deleteSelectedAnnotation();
          else performAction(kActionClear);
          return 0;
        case 'C':
          g_state.map = pet::nextColourMap(g_state.map);
          if (g_activePane >= 0 && g_activePane < kMaxPanes) {
            g_panes[g_activePane].ignoreFusionMap = false;
            g_panes[g_activePane].map = g_state.map;
            g_paneDirty[g_activePane] = true;
          }
          g_state.sliceDirty = true;
          return 0;
        case '0':
          leaveProjection();
          g_state.viewMode = 0;
          g_state.sliceDirty = true;
          syncModuleSideBySideView();
          return 0;
        case VK_OEM_COMMA:   // , — порог карты ниже (Shift — верхняя отсечка)
          mapAdjustThreshold(-1, GetKeyState(VK_SHIFT) < 0);
          return 0;
        case VK_OEM_PERIOD:  // . — порог карты выше
          mapAdjustThreshold(1, GetKeyState(VK_SHIFT) < 0);
          return 0;
        case 'N': {
          // Слой карты инструмента: показать/скрыть без пересчёта.
          if (ModuleResultTab* mt = activeModuleResultTab()) {
            if (!tabActiveMap(*mt)) {
              showWarning(window, "карты нет в результатах этого модуля", L"Aegleum: карта");
              return 0;
            }
            mt->showMap = !mt->showMap;
            g_state.sliceDirty = true;
            InvalidateRect(window, nullptr, FALSE);
            return 0;
          }
          if (!g_mapOverlay.loaded) {
            showWarning(window, "карты нет: запустите инструмент (I) с результатом overlay",
                        L"Aegleum: карта");
            return 0;
          }
          g_mapOverlay.visible = !g_mapOverlay.visible;
          g_state.sliceDirty = true;
          InvalidateRect(window, nullptr, FALSE);
          return 0;
        }
        case 'P': {
          // Куда кладём: рядом с exe, в папку shots. Так не зависим от прав
          // на «Документы» и путь легко найти.
          wchar_t module[MAX_PATH];
          GetModuleFileNameW(nullptr, module, MAX_PATH);
          std::wstring folder(module);
          const std::size_t slash = folder.find_last_of(L"\\/");
          if (slash != std::wstring::npos) folder.resize(slash);
          folder += L"/shots";
          std::wstring saved;
          std::string error;
          if (saveProtocol(folder, saved, error)) {
            showWarning(window, narrow(saved), L"Aegleum: протокол сохранён");
          } else {
            showWarning(window, error, L"Aegleum: протокол");
          }
          return 0;
        }
        case 'O':
          openFromUi(openDialog(window));
          return 0;
        case 'A':
          applyAutoWindow();
          return 0;
        case VK_ESCAPE:
          if (g_vol3d.visible && (g_vol3d.lassoActive || g_vol3d.scissorActive)) {
            g_vol3d.lassoActive = false;
            g_vol3d.lassoScreenPts.clear();
            g_vol3d.scissorActive = false;
            g_vol3d.status = L"Режим вращения 3D (R)";
            InvalidateRect(window, nullptr, FALSE);
            return 0;
          }
          if (g_angleDraftActive || g_toolDragging || g_tool != kToolNone) {
            g_angleDraftActive = false;
            g_toolDragging = false;
            g_draft = Annotation{};
            g_tool = kToolNone;
            g_state.sliceDirty = true;
            InvalidateRect(window, nullptr, FALSE);
          } else if (g_layoutPopup.visible) toggleLayoutPopup();
          else if (g_pacsPanel.visible) togglePacsPanel();
          else if (g_seriesPanel.visible) toggleSeriesPanel();
          else DestroyWindow(window);
          return 0;
        default:
          return 0;
      }
      return 0;
    default:
      return DefWindowProcW(window, message, wParam, lParam);
  }
  return DefWindowProcW(window, message, wParam, lParam);
}

// Экспорт определён ниже: меню только вызывает его, чтобы не тянуть
// renderFrameToImage в этот блок.
void exportFramePng();
void exportSeriesDicom();

#ifdef _WIN32
int CALLBACK browseInitialFolderCallback(HWND window, UINT message, LPARAM, LPARAM data) {
  if (message == BFFM_INITIALIZED && data != 0) {
    SendMessageW(window, BFFM_SETSELECTIONW, TRUE, data);
  }
  return 0;
}
#endif

std::wstring pickFolderDialog(HWND owner, const wchar_t* title,
                              const std::wstring& initialFolder = {}) {
  BROWSEINFOW info{};
  info.hwndOwner = owner;
  info.lpszTitle = title;
  info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
#ifdef _WIN32
  if (!initialFolder.empty()) {
    info.lpfn = browseInitialFolderCallback;
    info.lParam = reinterpret_cast<LPARAM>(initialFolder.c_str());
  }
#else
  if (!initialFolder.empty()) info.initialDir = initialFolder.c_str();
#endif
  LPITEMIDLIST item = SHBrowseForFolderW(&info);
  if (item == nullptr) return {};
  wchar_t path[MAX_PATH] = {0};
  const bool ok = SHGetPathFromIDListW(item, path) != FALSE;
  ILFree(item);
  return ok ? std::wstring(path) : std::wstring();
}



#include "coreg_workspace.hpp"


#include "viewer_3d_panel.hpp"

bool handleCoregPanelClick(int x, int y) {
  ensureWorkspaceInit();
  const int coregIdx = findWorkspaceTab(L"coreg");
  if (coregIdx < 0 || g_activeTab != coregIdx) return false;
  if (!coregPanelHit(x, y)) return false;
  auto inside = [](const RECT& r, int x, int y) {
    return r.right > r.left && x >= r.left && x < r.right && y >= r.top && y < r.bottom;
  };
  if (g_coreg.compact) {
    if (inside(g_coreg.badgeReanchorRect, x, y)) {
      const int fp = g_coreg.fixedPane >= 0 ? g_coreg.fixedPane : 0;
      const int mp = g_coreg.movingPane >= 0 ? g_coreg.movingPane : 1;
      if (g_layout >= 2 && fp < g_layout && mp < g_layout) {
        storePane(g_activePane);
        double mmF[3] = {0, 0, 0}, nF[3] = {0, 0, 0};
        double mmM[3] = {0, 0, 0}, nM[3] = {0, 0, 0};
        if (panePlaneSample(fp, mmF, nF) && panePlaneSample(mp, mmM, nM)) {
          g_coreg.linkParams.rotateXDeg = 0.0;
          g_coreg.linkParams.rotateYDeg = 0.0;
          g_coreg.linkParams.rotateZDeg = 0.0;
          g_coreg.linkParams.translateX = mmM[0] - mmF[0];
          g_coreg.linkParams.translateY = mmM[1] - mmF[1];
          g_coreg.linkParams.translateZ = mmM[2] - mmF[2];
          g_coreg.linkActive = true;
          g_syncMode = 1;
          wchar_t buf[112];
          swprintf(buf, 112, L"● Связано (по срезам) · Δ %.1f/%.1f/%.1f мм",
                   g_coreg.linkParams.translateX, g_coreg.linkParams.translateY,
                   g_coreg.linkParams.translateZ);
          g_coreg.status = buf;
          ++g_frameEpoch;
          g_allPanesDirty = true;
          g_state.sliceDirty = true;
          InvalidateRect(g_state.window, nullptr, FALSE);
        }
      }
      return true;
    }
    if (inside(g_coreg.badgeSettingsRect, x, y)) {
      g_coreg.compact = false;
      InvalidateRect(g_state.window, nullptr, FALSE);
      return true;
    }
    if (inside(g_coreg.badgeResetRect, x, y)) {
      resetCoregistration();
      g_coreg.compact = false;
      g_coreg.status = L"Сброшено — выберите режим заново";
      InvalidateRect(g_state.window, nullptr, FALSE);
      return true;
    }
    auto repaintSub = [&]() {
      ++g_frameEpoch;
      g_allPanesDirty = true;
      g_state.sliceDirty = true;
      InvalidateRect(g_state.window, nullptr, FALSE);
      UpdateWindow(g_state.window);
    };
    if (inside(g_coreg.metricRect, x, y)) {
      g_coreg.metricMode = (g_coreg.metricMode + 1) % 3;
      InvalidateRect(g_state.window, nullptr, FALSE);
      return true;
    }
    if (inside(g_coreg.subModeRect, x, y)) {
      g_coreg.subtractMode = (g_coreg.subtractMode + 1) % 3;
      g_coreg.subtractModeUserSet = true;
      repaintSub();
      return true;
    }
    if (inside(g_coreg.slabRect, x, y)) {
      g_coreg.subtractSlab = g_coreg.subtractSlab == 1 ? 3 : (g_coreg.subtractSlab == 3 ? 5 : 1);
      repaintSub();
      return true;
    }
    if (inside(g_coreg.mapRect, x, y)) {
      g_coreg.subtractMap = (g_coreg.subtractMap + 1) % 4;
      repaintSub();
      return true;
    }
    if (inside(g_coreg.thrMinusRect, x, y)) {
      g_coreg.subtractThreshold = std::max(0.0, g_coreg.subtractThreshold - 0.05);
      repaintSub();
      return true;
    }
    if (inside(g_coreg.thrPlusRect, x, y)) {
      g_coreg.subtractThreshold = std::min(0.8, g_coreg.subtractThreshold + 0.05);
      repaintSub();
      return true;
    }
    if (inside(g_coreg.revealRect, x, y)) {
      g_coreg.revealActive = !g_coreg.revealActive;
      if (g_coreg.revealActive) g_coreg.manualAlignMode = false;
      repaintSub();
      return true;
    }
    if (inside(g_coreg.manualRect, x, y)) {
      g_coreg.manualAlignMode = !g_coreg.manualAlignMode;
      if (g_coreg.manualAlignMode) g_coreg.revealActive = false;
      repaintSub();
      return true;
    }
    return true;
  }
  if (inside(g_coreg.closeRect, x, y)) {
    closeCoregWorkspace();
    return true;
  }
  if (inside(g_coreg.tabCompareRect, x, y)) {
    g_coreg.uiMode = 0;
    if (!coregSelectionValid()) coregSmartAutoSelect();
    InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (inside(g_coreg.tabSubtractRect, x, y)) {
    g_coreg.uiMode = 1;
    if (!coregSelectionValid()) coregSmartAutoSelect();
    InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (inside(g_coreg.fixedRow, x, y)) {
    showCoregRecordMenu(false);
    return true;
  }
  if (inside(g_coreg.movingRow, x, y)) {
    showCoregRecordMenu(true);
    return true;
  }
  if (inside(g_coreg.swapRect, x, y)) {
    std::swap(g_coreg.fixedRecord, g_coreg.movingRecord);
    InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (inside(g_coreg.fuseCheckRect, x, y) && g_coreg.uiMode == 0) {
    g_coreg.withPetFusion = !g_coreg.withPetFusion;
    InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (inside(g_coreg.thrMinusRect, x, y)) {
    g_coreg.subtractThreshold = std::max(0.0, g_coreg.subtractThreshold - 0.05);
    ++g_frameEpoch;
    g_allPanesDirty = true;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    UpdateWindow(g_state.window);
    return true;
  }
  if (inside(g_coreg.thrPlusRect, x, y)) {
    g_coreg.subtractThreshold = std::min(0.8, g_coreg.subtractThreshold + 0.05);
    ++g_frameEpoch;
    g_allPanesDirty = true;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    UpdateWindow(g_state.window);
    return true;
  }
  if (inside(g_coreg.metricRect, x, y)) {
    g_coreg.metricMode = (g_coreg.metricMode + 1) % 3;
    InvalidateRect(g_state.window, nullptr, FALSE);
    return true;
  }
  if (inside(g_coreg.subModeRect, x, y)) {
    g_coreg.subtractMode = (g_coreg.subtractMode + 1) % 3;
    g_coreg.subtractModeUserSet = true;
    ++g_frameEpoch;
    g_allPanesDirty = true;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    UpdateWindow(g_state.window);
    return true;
  }
  if (inside(g_coreg.slabRect, x, y)) {
    g_coreg.subtractSlab = g_coreg.subtractSlab == 1 ? 3 : (g_coreg.subtractSlab == 3 ? 5 : 1);
    ++g_frameEpoch;
    g_allPanesDirty = true;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    UpdateWindow(g_state.window);
    return true;
  }
  if (inside(g_coreg.revealRect, x, y)) {
    g_coreg.revealActive = !g_coreg.revealActive;
    if (g_coreg.revealActive) g_coreg.manualAlignMode = false;
    ++g_frameEpoch;
    g_allPanesDirty = true;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    UpdateWindow(g_state.window);
    return true;
  }
  if (inside(g_coreg.manualRect, x, y)) {
    g_coreg.manualAlignMode = !g_coreg.manualAlignMode;
    if (g_coreg.manualAlignMode) g_coreg.revealActive = false;
    ++g_frameEpoch;
    g_allPanesDirty = true;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    UpdateWindow(g_state.window);
    return true;
  }
  if (inside(g_coreg.mapRect, x, y)) {
    // t74: цикл палитр карты вычитания (знак → серый → hot iron → радуга).
    g_coreg.subtractMap = (std::clamp(g_coreg.subtractMap, 0, 3) + 1) % 4;
    ++g_frameEpoch;
    g_allPanesDirty = true;
    g_state.sliceDirty = true;
    InvalidateRect(g_state.window, nullptr, FALSE);
    UpdateWindow(g_state.window);
    return true;
  }
  if (inside(g_coreg.primaryRect, x, y)) {
    if (g_coreg.uiMode == 0) runCompareWorkflow();
    else runSubtractWorkflow();
    return true;
  }
  return true;
}


void runSplitInterleavedTool() {
  int index = g_seriesPanel.selected;
  if (index < 0 || index >= static_cast<int>(g_seriesPanel.records.size())) {
    index = seriesPanelIndex(g_state.series.seriesInstanceUid);
  }
  pet::DicomSeries source = g_state.series;
  std::string error;
  if (index >= 0 && index < static_cast<int>(g_seriesPanel.records.size())) {
    const pet::SeriesRecord& rec = g_seriesPanel.records[static_cast<std::size_t>(index)];
    // Если выбрана другая серия в списке — читаем её файлы.
    if (rec.uid != g_state.series.seriesInstanceUid || source.slices.empty()) {
      const std::wstring root = widen(g_seriesPanel.root);
      if (!pet::scanDicom(narrow(root), source, error, {}, scanUidForRecord(rec.uid), &rec.files)) {
        showWarning(g_state.window, error.empty() ? "не удалось прочитать серию" : error,
                    L"Split");
        return;
      }
    }
  }
  if (source.slices.empty()) {
    showWarning(g_state.window, "нет открытой серии для split", L"Split");
    return;
  }
  std::vector<pet::DicomSeries> parts;
  if (!pet::splitInterleavedSeries(source, parts, error)) {
    showWarning(g_state.window, error, L"Split");
    return;
  }
  // Вставляем части сразу после исходной записи в панели.
  const int insertAt = index >= 0 ? index + 1 : static_cast<int>(g_seriesPanel.records.size());
  for (std::size_t i = 0; i < parts.size(); ++i) {
    pet::SeriesRecord record;
    record.uid = parts[i].seriesInstanceUid;
    record.description = parts[i].description;
    record.modality = parts[i].modality;
    record.studyUid = parts[i].studyInstanceUid.empty() ? source.studyInstanceUid
                                                        : parts[i].studyInstanceUid;
    // studyInstanceUid field on DicomSeries?
    record.patientName = parts[i].patientName;
    record.studyDate = parts[i].studyDate;
    record.studyDescription = parts[i].description;
    record.sliceCount = static_cast<int>(parts[i].slices.size());
    record.files.reserve(parts[i].slices.size());
    for (const pet::DicomSlice& slice : parts[i].slices) {
      if (!slice.path.empty()) record.files.push_back(slice.path);
    }
    if (!record.files.empty()) record.firstPath = record.files.front();
    if (!record.files.empty()) {
      record.previewPath = record.files[record.files.size() / 2];
    }
    g_seriesPanel.records.insert(
        g_seriesPanel.records.begin() + insertAt + static_cast<int>(i), std::move(record));
    g_seriesPanel.thumbs.insert(g_seriesPanel.thumbs.begin() + insertAt + static_cast<int>(i),
                                {});
  }
  g_seriesPanel.visible = true;
  g_thumbPending = 0;
  g_state.sliceDirty = true;
  if (g_state.window) InvalidateRect(g_state.window, nullptr, FALSE);
  showWarning(g_state.window,
              "получено серий: " + std::to_string(parts.size()) +
                  " — откройте нужную из списка слева",
              L"Split: готово");
}

void executeMenuCommand(int command) {
  switch (command) {
    case kMenuOpenFolder: {
      const std::wstring path = pickFolderDialog(g_state.window, L"Папка с исследованием");
      if (!path.empty()) openDroppedStudy({path});
      break;
    }
    case kMenuOpenFile: {
      const std::wstring path = openDialog(g_state.window);
      if (!path.empty()) openFromUi(path);
      break;
    }
    case kMenuOpenZip: {
      wchar_t file[MAX_PATH] = {0};
      OPENFILENAMEW dialog{};
      dialog.lStructSize = sizeof(dialog);
      dialog.hwndOwner = g_state.window;
      dialog.lpstrFile = file;
      dialog.nMaxFile = MAX_PATH;
      dialog.lpstrFilter = L"ZIP-архив (*.zip)\0*.zip\0";
      dialog.lpstrTitle = L"Архив с исследованием";
      dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
      if (GetOpenFileNameW(&dialog)) openDroppedStudy({std::wstring(file)});
      break;
    }
    case kMenuOpenNifti: {
      std::vector<wchar_t> file(65536, 0);
      OPENFILENAMEW dialog{};
      dialog.lStructSize = sizeof(dialog);
      dialog.hwndOwner = g_state.window;
      dialog.lpstrFile = file.data();
      dialog.nMaxFile = static_cast<DWORD>(file.size());
      dialog.lpstrFilter = L"NIfTI (*.nii;*.nii.gz)\0*.nii;*.nii.gz\0Все файлы\0*.*\0";
      dialog.lpstrTitle = L"Открыть NIfTI (можно несколько файлов)";
      dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR |
                     OFN_ALLOWMULTISELECT | OFN_EXPLORER;
      if (GetOpenFileNameW(&dialog)) {
        std::vector<std::wstring> picked;
        const wchar_t* cursor = file.data();
        const std::wstring first(cursor);
        cursor += first.size() + 1;
        if (*cursor == L'\0') {
          picked.push_back(first);
        } else {
          while (*cursor != L'\0') {
            const std::wstring name(cursor);
            cursor += name.size() + 1;
            picked.push_back(first + L"/" + name);
          }
        }
        if (picked.size() == 1) openFromUi(picked.front());
        else openNiftiFilesFromDialog(picked);
      }
      break;
    }
    case kMenuAddFolder: {
      const std::wstring path = pickFolderDialog(g_state.window, L"Добавить папку к текущему списку");
      if (!path.empty()) appendStudyPath(path);
      break;
    }
    case kMenuAddZip: {
      wchar_t file[MAX_PATH] = {0};
      OPENFILENAMEW dialog{};
      dialog.lStructSize = sizeof(dialog);
      dialog.hwndOwner = g_state.window;
      dialog.lpstrFile = file;
      dialog.nMaxFile = MAX_PATH;
      dialog.lpstrFilter = L"ZIP-архив (*.zip)\0*.zip\0";
      dialog.lpstrTitle = L"Добавить ZIP к текущему списку";
      dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
      if (GetOpenFileNameW(&dialog)) {
        const std::wstring root = unpackArchiveToTemp(std::wstring(file));
        if (!root.empty()) appendStudyPath(root);
      }
      break;
    }
    case kMenuMeasureRuler:
      setMeasurementTool(kToolRuler);
      break;
    case kMenuMeasureRoi:
      setMeasurementTool(kToolRoi);
      break;
    case kMenuMeasureVoi:
      setMeasurementTool(kToolVoi);
      break;
    case kMenuMeasureThreshold:
      setMeasurementTool(kToolThresholdVoi);
      break;
    case kMenuMeasureArea:
      setMeasurementTool(kToolArea);
      break;
    case kMenuMeasureAngle:
      setMeasurementTool(kToolAngle);
      break;
    case kMenuMeasureArrow:
      setMeasurementTool(kToolArrow);
      break;
    case kMenuMeasurePencil:
      setMeasurementTool(kToolPencil);
      break;
    case kMenuThresholdPercent:
      setThresholdMode(0);
      break;
    case kMenuThresholdBw:
      setThresholdMode(1);
      break;
    case kMenuThresholdLbm:
      setThresholdMode(2);
      break;
    case kMenuMeasureClear:
      g_selectedAnnotation = -1;
      { std::vector<int> droppedThresholds;
      for (const Annotation& a : g_annotations) {
        if (a.pane == g_activePane && a.tool == kToolThresholdVoi) droppedThresholds.push_back(a.thresholdId);
      }
      g_annotations.erase(std::remove_if(g_annotations.begin(), g_annotations.end(),
                                         [](const Annotation& a) {
                                           return a.pane == g_activePane;
                                         }),
                          g_annotations.end());
      for (int id : droppedThresholds) dropThresholdId(id);
      if (std::none_of(g_annotations.begin(), g_annotations.end(), [](const Annotation& a) {
            return a.tool == kToolThresholdVoi;
          })) {
        clearThresholdBank();
      }
      }
      g_state.sliceDirty = true;
      InvalidateRect(g_state.window, nullptr, FALSE);
      break;
    case kMenuExportPng:
      exportFramePng();
      break;
    case kMenuExportDicom:
      exportSeriesDicom();
      break;
    case kMenuExportPacs:
    case kMenuExportPacsSeries:
    case kMenuExportPacsStudy:
    case kMenuExportPacsAll: {
      std::vector<std::filesystem::path> files;
      std::set<std::string> seen;
      auto addPath = [&](const std::string& p) {
        if (p.empty() || !seen.insert(p).second) return;
        files.push_back(std::filesystem::u8path(p));
      };
      std::wstring summary;
      if (command == kMenuExportPacs || command == kMenuExportPacsSeries) {
        for (const pet::DicomSlice& sl : g_state.series.slices) addPath(sl.path);
        const std::wstring desc = widen(g_state.series.description.empty()
                                            ? g_state.series.modality
                                            : g_state.series.description);
        summary = L"Текущая серия: " + desc + L" (" + std::to_wstring(files.size()) + L" файлов)";
      } else if (command == kMenuExportPacsStudy) {
        const std::string studyUid = g_state.series.studyInstanceUid;
        const std::string patName = g_state.series.patientName;
        for (const pet::SeriesRecord& rec : g_seriesPanel.records) {
          const bool match = !studyUid.empty() ? (rec.studyUid == studyUid)
                                               : (!patName.empty() && rec.patientName == patName);
          if (!match) continue;
          if (!rec.files.empty()) {
            for (const std::string& f : rec.files) addPath(f);
          } else if (!rec.firstPath.empty()) {
            addPath(rec.firstPath);
          }
        }
        for (const pet::DicomSlice& sl : g_state.series.slices) addPath(sl.path);
        const std::wstring who = dicomPatientName(g_state.series.patientName);
        summary = L"Исследование пациента: " + (who.empty() ? L"текущее" : who) +
                  L" (" + std::to_wstring(files.size()) + L" файлов)";
      } else {
        for (const pet::SeriesRecord& rec : g_seriesPanel.records) {
          if (!rec.files.empty()) {
            for (const std::string& f : rec.files) addPath(f);
          } else if (!rec.firstPath.empty()) {
            addPath(rec.firstPath);
          }
        }
        for (int p = 0; p < kMaxPanes; ++p) {
          if (g_paneSeries[p].loaded) {
            for (const pet::DicomSlice& sl : g_paneSeries[p].series.slices) addPath(sl.path);
          }
        }
        for (const pet::DicomSlice& sl : g_state.series.slices) addPath(sl.path);
        summary = L"Все открытые исследования (" + std::to_wstring(files.size()) + L" файлов)";
      }
      if (files.empty()) {
        showWarning(g_state.window, "нет открытых DICOM-файлов для отправки в PACS",
                    L"Aegleum: отправка в PACS");
        break;
      }
      pacs_dialog::openSendDialog(g_state.window, summary, std::move(files));
      break;
    }
    case kMenuTransformCcw:
    case kMenuTransformCw:
    case kMenuTransform180:
    case kMenuTransformFlipH:
    case kMenuTransformFlipV:
    case kMenuTransformReset: {
      const int p = std::clamp(g_activePane, 0, kMaxPanes - 1);
      Pane& pane = g_panes[p];
      if (command == kMenuTransformCcw) {
        pane.rotQuarter = (pane.rotQuarter + 3) & 3;
        std::swap(pane.flipH, pane.flipV);
      } else if (command == kMenuTransformCw) {
        pane.rotQuarter = (pane.rotQuarter + 1) & 3;
        std::swap(pane.flipH, pane.flipV);
      } else if (command == kMenuTransform180) {
        pane.rotQuarter = (pane.rotQuarter + 2) & 3;
      } else if (command == kMenuTransformFlipH) {
        pane.flipH = !pane.flipH;
      } else if (command == kMenuTransformFlipV) {
        pane.flipV = !pane.flipV;
      } else if (command == kMenuTransformReset) {
        pane.rotQuarter = 0;
        pane.flipH = false;
        pane.flipV = false;
      }
      g_paneDirty[p] = true;
      g_state.sliceDirty = true;
      InvalidateRect(g_state.window, nullptr, FALSE);
      break;
    }
    case kMenuCoregister:
      g_coreg.uiMode = 0;
      openCoregPanel();
      break;
    case kMenuCoregSubtract:
      g_coreg.uiMode = 1;
      openCoregPanel();
      break;
    case kMenuCoregReset:
      resetCoregistration();
      break;
    case kMenuSplitInterleaved:
      runSplitInterleavedTool();
      break;
    default:
      break;
  }
}
}  // namespace

#include "diagnostics_harness.hpp"

#include "pacs_stream.hpp"

// --pacstest <конфиг> <префикс>: сквозная проверка окна ПАКС без ручного
// ввода — C-FIND, выбор исследования, C-MOVE на локальный SCP и открытие
// полученной папки. Конфиг (по строке):
//   server|AE|host|port
//   local|AE|port
//   query|*
int runPacsTest(const std::wstring& configPath, const std::wstring& prefix) {
  std::string config;
  if (FILE* file = _wfopen(configPath.c_str(), L"rb")) {
    char buffer[4096];
    std::size_t got = 0;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) config.append(buffer, got);
    std::fclose(file);
  }
  std::string serverAe = "SOURCE";
  std::string host = "127.0.0.1";
  std::string localAe = "PETVIEWER";
  std::string query = "*";
  std::string date;
  int port = 11120;
  int localPort = 11122;
  std::size_t at = 0;
  while (at < config.size()) {
    std::size_t end = config.find('\n', at);
    if (end == std::string::npos) end = config.size();
    std::string line = config.substr(at, end - at);
    at = end + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
      const std::size_t bar = line.find('|', start);
      parts.push_back(line.substr(start, bar == std::string::npos ? std::string::npos : bar - start));
      if (bar == std::string::npos) break;
      start = bar + 1;
    }
    if (parts.size() >= 4 && parts[0] == "server") {
      serverAe = parts[1];
      host = parts[2];
      port = std::atoi(parts[3].c_str());
    } else if (parts.size() >= 3 && parts[0] == "local") {
      localAe = parts[1];
      localPort = std::atoi(parts[2].c_str());
    } else if (parts.size() >= 2 && parts[0] == "query") {
      query = parts[1];
    } else if (parts.size() >= 2 && parts[0] == "date") {
      date = parts[1];
    }
  }

  g_state.quiet = true;
  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.style = CS_HREDRAW | CS_VREDRAW;
  windowClass.lpfnWndProc = windowProc;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.lpszClassName = L"PetViewerPacsTest";
  RegisterClassExW(&windowClass);
  HWND window = CreateWindowExW(0, windowClass.lpszClassName, L"PACS test", WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, 1200, 800, nullptr, nullptr,
                                windowClass.hInstance, nullptr);
  if (!window) return 1;
  g_state.window = window;
  if (!createDevice(window)) return 1;
  ShowWindow(window, SW_HIDE);
  pacs_dialog::open(window);
  HWND dialog = pacs_dialog::g.window;
  if (!dialog) return 1;
  pacs_dialog::g.nodes.clear();
  pacs_dialog::g.nodes.push_back(pet::PacsNode{serverAe, host, static_cast<std::uint16_t>(port)});
  pacs_dialog::g.localAeValue = widen(localAe);
  pacs_dialog::g.localPortValue = localPort;
  pacs_dialog::refreshServers(0);
  SetWindowTextW(pacs_dialog::g.patient, widen(query).c_str());
  SetWindowTextW(pacs_dialog::g.date, widen(date).c_str());

  const auto pump = [&](int milliseconds) {
    const ULONGLONG until = GetTickCount64() + static_cast<ULONGLONG>(milliseconds);
    while (GetTickCount64() < until) {
      MSG message{};
      while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
      }
      Sleep(10);
    }
  };
  pump(200);
  std::string report;
  report += "server " + serverAe + " " + host + ":" + std::to_string(port) +
            " local " + localAe + ":" + std::to_string(localPort) +
            " query " + query + " date " + (date.empty() ? "any" : date) + "\n";
  {
    std::string echoError;
    const bool echoOk = pet::PacsClient(localAe).echo(
        pet::PacsNode{serverAe, host, static_cast<std::uint16_t>(port)}, echoError);
    report += std::string("echo ") + (echoOk ? "ok" : ("FAIL " + echoError)) + "\n";
  }
  pacs_dialog::startFind();
  const ULONGLONG findDeadline = GetTickCount64() + 20000;
  while (pacs_dialog::g.busy && GetTickCount64() < findDeadline) pump(50);
  report += "studies " + std::to_string(pacs_dialog::g.found.size()) +
            " query " + pacs_dialog::g.lastFindQuery +
            " error " + pacs_dialog::g.lastFindError + "\n";
  for (const pet::PacsStudy& study : pacs_dialog::g.found) {
    report += "  " + study.studyInstanceUid + " " + study.patientName + " " + study.studyDate +
              " series " + std::to_string(study.seriesCount) + "\n";
  }
  captureWindowToBmp(dialog, prefix + L"-find.bmp");
  if (!pacs_dialog::g.found.empty()) {
#ifdef _WIN32
    SendMessageW(pacs_dialog::g.studies, LB_SETCURSEL, 0, 0);
#endif
    pacs_dialog::startRetrieve();
    const ULONGLONG retrieveDeadline = GetTickCount64() + 120000;
    while (pacs_dialog::g.busy && GetTickCount64() < retrieveDeadline) pump(50);
    report += "slices " + std::to_string(g_state.series.slices.size()) + "\n";
    report += "patient " + g_state.series.patientName + "\n";
  }
  if (g_state.window && !g_state.series.slices.empty()) {
    g_state.sliceIndex = g_state.sliceCount / 2;
    g_state.sliceDirty = true;
    render(window);
    RECT client{};
    GetClientRect(window, &client);
    ByteImage image;
    if (renderFrameToImage(window, static_cast<int>(client.right - client.left),
                           static_cast<int>(client.bottom - client.top), image)) {
      writeBmp(prefix + L"-opened.bmp", image.width, image.height, image.pixels);
      report += "opened bmp written\n";
    }
  }
  if (FILE* file = _wfopen((prefix + L".txt").c_str(), L"wb")) {
    std::fwrite(report.data(), 1, report.size(), file);
    std::fclose(file);
  }
  releaseAll();
  DestroyWindow(window);
  return g_state.series.slices.empty() ? 2 : 0;
}


#include "aegleum_icon_data.hpp"

#include "about_dialog.hpp"

// --coregpair <fixed папка> <moving папка> <префикс вывода>: жёсткая
// корегистрация двух серий из командной строки без окна. Пишет отчёт
// <префикс>.txt и красно-зелёные композиты срезов до/после (fixed — красный,
// moving — зелёный; совпадение — жёлтое) для проверки точности на реальных
// данных.
int runCoregPair(const std::wstring& fixedPath, const std::wstring& movingPath,
                 const std::wstring& outPrefix) {
  std::ostringstream report;
  report << "coregpair\n";
  std::string error;
  pet::DicomSeries fs, ms;
  bool loaded = pet::scanDicom(narrow(fixedPath), fs, error);
  report << "fixed_scan=" << (loaded ? "ok" : "FAIL " + error) << "\n";
  if (!loaded) {
    std::ofstream(nativePath(outPrefix + L".txt"), std::ios::binary) << report.str();
    return 2;
  }
  error.clear();
  loaded = pet::scanDicom(narrow(movingPath), ms, error);
  report << "moving_scan=" << (loaded ? "ok" : "FAIL " + error) << "\n";
  if (!loaded) {
    std::ofstream(nativePath(outPrefix + L".txt"), std::ios::binary) << report.str();
    return 2;
  }
  report << "fixed_desc=" << fs.description << " mod=" << fs.modality
         << " slices=" << fs.slices.size() << "\n";
  report << "moving_desc=" << ms.description << " mod=" << ms.modality
         << " slices=" << ms.slices.size() << "\n";
  pet::VolumeGrid fixedGrid, movingGrid;
  if (!pet::buildVolumeGrid(fs, fixedGrid, error)) {
    report << "fixed_volume=FAIL " << error << "\n";
    std::ofstream(nativePath(outPrefix + L".txt"), std::ios::binary) << report.str();
    return 2;
  }
  error.clear();
  if (!pet::buildVolumeGrid(ms, movingGrid, error)) {
    report << "moving_volume=FAIL " << error << "\n";
    std::ofstream(nativePath(outPrefix + L".txt"), std::ios::binary) << report.str();
    return 2;
  }
  auto describe = [](const pet::VolumeGrid& g) {
    std::ostringstream o;
    o << g.width << "x" << g.height << "x" << g.depth << " sp=" << g.spacingX << "/"
      << g.spacingY << "/" << g.spacingZ << " origin=" << g.origin[0] << "/" << g.origin[1]
      << "/" << g.origin[2];
    return o.str();
  };
  report << "fixed_grid=" << describe(fixedGrid) << "\n";
  report << "moving_grid=" << describe(movingGrid) << "\n";
  const bool useNcc = fs.modality == ms.modality;
  report << "metric=" << (useNcc ? "NCC" : "NMI") << "\n";

  pet::FusionParams params;
  params.lowPercentile = 20.0;
  params.highPercentile = 99.5;
  params.thresholdPercentile = 40.0;
  const auto t0 = std::chrono::steady_clock::now();
  const bool ok = pet::estimateRigidCoregistration(
      fixedGrid, movingGrid, params, error, useNcc,
      [](int percent, const std::string& stage) {
        std::fprintf(stdout, "coreg %d%% %s\n", percent, stage.c_str());
        std::fflush(stdout);
      });
  const double elapsedMs =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  report << "ok=" << (ok ? 1 : 0) << " time_ms=" << elapsedMs << "\n";
  report << "params tx/ty/tz=" << params.translateX << "/" << params.translateY << "/"
         << params.translateZ << " rx/ry/rz=" << params.rotateXDeg << "/" << params.rotateYDeg
         << "/" << params.rotateZDeg << "\n";
  report << "message=" << error << "\n";

  // Композит «fixed красный — moving зелёный» для 3 срезов и метрика NCC.
  auto percentiles = [](const pet::VolumeGrid& g, double& lo, double& hi) {
    std::vector<double> v;
    const int step = std::max(1, std::max(g.width, g.height) / 64);
    for (int z = 0; z < g.depth; z += std::max(1, g.depth / 32))
      for (int y = 0; y < g.height; y += step)
        for (int x = 0; x < g.width; x += step) v.push_back(static_cast<double>(g.at(x, y, z)));
    std::sort(v.begin(), v.end());
    lo = v.empty() ? 0.0 : v[v.size() * 2 / 100];
    hi = v.empty() ? 1.0 : v[v.size() * 98 / 100];
    if (hi <= lo) hi = lo + 1.0;
  };
  double fLo = 0, fHi = 1, mLo = 0, mHi = 1;
  percentiles(fixedGrid, fLo, fHi);
  percentiles(movingGrid, mLo, mHi);
  auto writeComposite = [&](const pet::ResampledVolume& aligned, const std::wstring& path,
                            double& nccOut) {
    const int zs[3] = {std::max(1, fixedGrid.depth / 4),
                       fixedGrid.depth / 2,
                       std::max(1, fixedGrid.depth * 3 / 4)};
    const int w = fixedGrid.width, h = fixedGrid.height;
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * 3 * h * 4, 0);
    double sf = 0, sm = 0, sff = 0, smm = 0, sfm = 0;
    long long n = 0;
    for (int i = 0; i < 3; ++i) {
      const int z = std::min(zs[i], fixedGrid.depth - 1);
      for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
          const std::size_t vi = (static_cast<std::size_t>(z) * h + y) * w + x;
          const double f = std::clamp((fixedGrid.at(x, y, z) - fLo) / (fHi - fLo), 0.0, 1.0);
          double m = 0.0;
          const bool cov = vi < aligned.covered.size() && aligned.covered[vi] != 0;
          if (cov) m = std::clamp((aligned.values[vi] - mLo) / (mHi - mLo), 0.0, 1.0);
          if (i == 1 && cov && f > 0.05 && m > 0.05) {
            sf += f; sm += m; sff += f * f; smm += m * m; sfm += f * m; ++n;
          }
          const std::size_t pi = (static_cast<std::size_t>(y) * w * 3 + i * w + x) * 4;
          rgba[pi] = static_cast<std::uint8_t>(f * 225.0);
          rgba[pi + 1] = static_cast<std::uint8_t>(m * 225.0);
          rgba[pi + 2] = static_cast<std::uint8_t>(std::min(f, m) * 60.0);
          rgba[pi + 3] = 255;
        }
      }
    }
    nccOut = 0.0;
    if (n > 100) {
      const double mf = sf / n, mm = sm / n;
      const double vf = sff / n - mf * mf, vm = smm / n - mm * mm;
      const double cv = sfm / n - mf * mm;
      if (vf > 1e-12 && vm > 1e-12) nccOut = cv / std::sqrt(vf * vm);
    }
    writeBmp(path, w * 3, h, rgba);
  };
  pet::ResampledVolume before, after;
  pet::FusionParams zero;
  double nccBefore = 0.0, nccAfter = 0.0;
  if (pet::resampleOntoRigid(movingGrid, fixedGrid, zero, before)) {
    writeComposite(before, outPrefix + L"_before.bmp", nccBefore);
  }
  if (ok && pet::resampleOntoRigid(movingGrid, fixedGrid, params, after)) {
    writeComposite(after, outPrefix + L"_after.bmp", nccAfter);
  }
  report << "ncc_before=" << nccBefore << " ncc_after=" << nccAfter << "\n";
  std::ofstream(nativePath(outPrefix + L".txt"), std::ios::binary) << report.str();
  std::fprintf(stdout, "%s", report.str().c_str());
  std::fflush(stdout);
  return ok ? 0 : 1;
}

#ifndef _WIN32
#include "linux_cli.hpp"
int main(int argc, char** argv) {
  HINSTANCE instance = nullptr;
  int showCommand = SW_SHOWNORMAL;
  std::vector<std::wstring> arguments;
  for (int i = 0; i < argc; ++i) arguments.push_back(linuxWide(argv[i]));
  LinuxOptions options;
  const int result = options.parse(arguments);
  if (result >= 0) return result;
#else
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int showCommand) {
  SetUnhandledExceptionFilter(crashFilter);
  int argumentCount = 0;
  LPWSTR* rawArguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
  // Копируем сразу: CommandLineToArgvW освобождается, а аргументы нужны и ниже.
  std::vector<std::wstring> arguments;
  for (int i = 0; i < argumentCount; ++i) arguments.emplace_back(rawArguments[i]);
  if (rawArguments) LocalFree(rawArguments);
#endif
  mpr3d::cursorSink = syncPanesToCursorMm;
  QueryPerformanceFrequency(&g_state.frequency);
  QueryPerformanceCounter(&g_state.lastCounter);
  const std::wstring firstArgument = arguments.size() > 1 ? arguments[1] : L"";
  const std::wstring secondArgument = arguments.size() > 2 ? arguments[2] : L"";
  if (firstArgument == L"--tool-sidecar-stub") return runToolSidecarStub();
  if (firstArgument == L"--nifti-info") {
    const std::wstring pathW = secondArgument;
    std::string report = "nifti-info\n";
    pet::NiftiVolume vol;
    std::string error;
    const bool loaded = !pathW.empty() && pet::loadNiftiFile(narrow(pathW), vol, error);
    if (!loaded) {
      report += "load: FAIL " + error + "\n";
    } else {
      pet::NiftiViewerVolume packed;
      const bool packedOk = pet::niftiToViewerVolume(vol, narrow(pathW), packed, error);
      report += "load: ok\n";
      report += "dim: " + std::to_string(vol.dim[0]) + "x" + std::to_string(vol.dim[1]) + "x" +
                std::to_string(vol.dim[2]) + "\n";
      report += "frames: " + std::to_string(vol.frames) + "\n";
      report += "time_spacing: " + std::to_string(vol.timeSpacing) + "\n";
      report += "spacing_mm: " + std::to_string(vol.spacing[0]) + " " + std::to_string(vol.spacing[1]) + " " +
                std::to_string(vol.spacing[2]) + "\n";
      report += "range: " + std::to_string(vol.minValue) + " .. " + std::to_string(vol.maxValue) + "\n";
      report += "viewer_pack: " + std::string(packedOk ? "ok" : error) + "\n";
      if (packedOk) {
        report += "viewer_voxels: " + std::to_string(packed.voxels.size()) + "\n";
        report += "viewer_slices: " + std::to_string(packed.series.slices.size()) + "\n";
        report += "window: " + std::to_string(packed.series.windowCenter) + " / " +
                  std::to_string(packed.series.windowWidth) + "\n";
      }
    }
    const std::wstring folder = exeFolder();
    const std::wstring reportPath = folder + L"/nifti-info.txt";
    FILE* f = _wfopen(reportPath.c_str(), L"wb");
    if (f) { fprintf(f, "%s", report.c_str()); fclose(f); }
    fprintf(stdout, "%s", report.c_str());
    fflush(stdout);
    return loaded ? 0 : 2;
  }

  if (firstArgument == L"--selftest") return runSelfTest(secondArgument);
  if (firstArgument == L"--coregpair") {
    if (arguments.size() < 5) return 1;
    return runCoregPair(arguments[2], arguments[3], arguments[4]);
  }
  if (firstArgument == L"--set-modules-dir") {
    std::string message;
    const bool ok = module_install::setModulesDir(secondArgument, message);
    const std::wstring folder = exeFolder();
    const std::wstring reportPath = folder + L"/set-modules-dir.txt";
    FILE* f = _wfopen(reportPath.c_str(), L"wb");
    if (f) {
      fprintf(f, "%s\n", message.c_str());
      fclose(f);
    }
    fprintf(stdout, "%s\n", message.c_str());
    fflush(stdout);
    return ok ? 0 : 2;
  }
  if (firstArgument == L"--install-module") {
    std::string message;
    const bool ok = module_install::installFromPath(secondArgument, message);
    const std::wstring folder = exeFolder();
    const std::wstring reportPath = folder + L"/install-module.txt";
    FILE* f = _wfopen(reportPath.c_str(), L"wb");
    if (f) {
      fprintf(f, "%s\n", message.c_str());
      fclose(f);
    }
    FILE* out = stdout;
    fprintf(out, "%s\n", message.c_str());
    fflush(out);
    return ok ? 0 : 2;
  }
  if (firstArgument == L"--list-modules") {
    const std::string report = module_install::listInstalled();
    const std::wstring folder = exeFolder();
    const std::wstring reportPath = folder + L"/list-modules.txt";
    FILE* f = _wfopen(reportPath.c_str(), L"wb");
    if (f) {
      fprintf(f, "%s", report.c_str());
      fclose(f);
    }
    fprintf(stdout, "%s", report.c_str());
    fflush(stdout);
    return 0;
  }
  if (firstArgument == L"--open-report") {
    if (arguments.size() < 3) return 1;
    const std::wstring path = arguments[2];
    const HINSTANCE opened = ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    const bool ok = reinterpret_cast<uintptr_t>(opened) > 32;
    std::ofstream(nativePath(path + L".open.txt"), std::ios::binary)
        << "open-report path=" << narrow(path) << "\n"
        << "shell_status=" << reinterpret_cast<uintptr_t>(opened) << "\n"
        << "ok=" << (ok ? 1 : 0) << "\n";
    return ok ? 0 : 1;
  }
#ifndef _WIN32
  if (firstArgument == L"--coregtest") {
    std::string report;
    const bool ok = pet::selfTestRigidCoregistration(report);
    std::puts(report.c_str());
    return ok ? 0 : 2;
  }
  if (!gtk_init_check(nullptr, nullptr)) {
    std::fputs("Aegleum: недоступен графический дисплей GTK\n", stderr);
    return 1;
  }
  g_set_prgname("aegleum");
  g_set_application_name("Aegleum");
  if (auto* defIcon = createAppIcon(128)) {
    gtk_window_set_default_icon(defIcon);
    g_object_unref(defIcon);
  }
  // GTK selects the user's locale, but DICOM, CSV and module parameters
  // require a decimal point independently of the desktop language.
  std::setlocale(LC_NUMERIC, "C");
  if (options.printScale) {
    auto* monitor = gdk_display_get_monitor(gdk_display_get_default(), 0);
    std::printf("pet-viewer UI scale: %d\n", monitor ? gdk_monitor_get_scale_factor(monitor) : 1);
    return 0;
  }
#endif
  cleanupStaleTempFolders();
  if (firstArgument == L"--shot") {
    // --shot <серия|nii> <файл.bmp> [--view N] [--fuse <путь>] [--map <nii>]
    //   [--tool ruler|roi|voi|threshold] [--curve <csv>] [--tools] [--live]
    // view: 0 stack, 1/2/3 MPR, 4 MIP, 5 VR, 6 layout 2x2, 7 coreg panel, 12/13 3D tab, 14 3D MPR fusion window
    std::wstring output = arguments.size() > 3 ? arguments[3] : L"shot.bmp";
    int view = 0;
    std::wstring petPath;
    std::wstring petPath2;  // второй ПЭТ для --view 8 (сравнение двух исследований)
    std::wstring mapPath;
    std::wstring tool;
    std::wstring curvePath;
    bool showTools = false;
    bool live = false;
    for (std::size_t i = 4; i < arguments.size(); ++i) {
      if (arguments[i] == L"--view" && i + 1 < arguments.size()) view = _wtoi(arguments[++i].c_str());
      else if (arguments[i] == L"--fuse" && i + 1 < arguments.size()) petPath = arguments[++i];
      else if (arguments[i] == L"--fuse2" && i + 1 < arguments.size()) petPath2 = arguments[++i];
      else if (arguments[i] == L"--map" && i + 1 < arguments.size()) mapPath = arguments[++i];
      else if (arguments[i] == L"--tool" && i + 1 < arguments.size()) tool = arguments[++i];
      else if (arguments[i] == L"--curve" && i + 1 < arguments.size()) curvePath = arguments[++i];
      else if (arguments[i] == L"--tools") showTools = true;
      else if (arguments[i] == L"--live") live = true;
      else if (arguments[i] == L"--append" && i + 1 < arguments.size())
        g_shotAppendPaths.push_back(arguments[++i]);
    }
    return runShot(secondArgument, output, view, petPath, mapPath, tool, curvePath, showTools, live, petPath2);
  }

  if (firstArgument == L"--pacsshot") {
    return runPacsShot(secondArgument.empty() ? L"pacs.bmp" : secondArgument);
  }
  if (firstArgument == L"--pacstest") {
    const std::wstring prefix = arguments.size() > 3 ? arguments[3] : L"pacstest";
    return runPacsTest(secondArgument, prefix);
  }
  if (firstArgument == L"--coregtest") {
    std::string report;
    const bool ok = pet::selfTestRigidCoregistration(report);
    FILE* out = stdout;
    fprintf(out, "%s\n", report.c_str());
    fflush(out);
    // Дублируем в файл рядом с exe — у subsystem windows stdout может быть пуст.
    wchar_t path[32768] = {0};
    GetModuleFileNameW(nullptr, path, 32768);
    std::wstring file = path;
    const auto slash = file.find_last_of(L"\\/");
    if (slash != std::wstring::npos) file.resize(slash + 1);
    file += L"coregtest.txt";
    FILE* f = _wfopen(file.c_str(), L"wb");
    if (f) { fprintf(f, "%s\n", report.c_str()); fclose(f); }
    return ok ? 0 : 2;
  }

  if (firstArgument == L"--gputest") {
    // --gputest <серия> [--fuse <ПЭТ>]
    std::wstring petPath;
    for (std::size_t i = 2; i + 1 < arguments.size(); ++i) {
      if (arguments[i] == L"--fuse") petPath = arguments[i + 1];
    }
    return runGpuTest(secondArgument, petPath);
  }

  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.style = CS_HREDRAW | CS_VREDRAW;
  windowClass.lpfnWndProc = windowProc;
  windowClass.hInstance = instance;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.hbrBackground = nullptr;
#ifdef _WIN32
  windowClass.hIcon = createAppIcon(GetSystemMetrics(SM_CXICON));
  windowClass.hIconSm = createAppIcon(GetSystemMetrics(SM_CXSMICON));
#endif
  windowClass.lpszClassName = L"PetViewerNativeWindow";
  if (!RegisterClassExW(&windowClass)) {
    MessageBoxW(nullptr, L"Window class registration failed", L"Aegleum", MB_ICONERROR);
    return 1;
  }

  RECT desired{0, 0, 512 * 2, 512 * 2};
#ifndef _WIN32
  desired = {0, 0, options.width, options.height};
  if (options.sized) showCommand = SW_SHOW;
#endif
  AdjustWindowRect(&desired, WS_OVERLAPPEDWINDOW, FALSE);
  HWND window = CreateWindowExW(0, windowClass.lpszClassName, L"Aegleum 1.4.0",
                                WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                desired.right - desired.left, desired.bottom - desired.top,
                                nullptr, nullptr, instance, nullptr);
  if (!window) {
    MessageBoxW(nullptr, L"Window creation failed", L"Aegleum", MB_ICONERROR);
    return 1;
  }
  g_state.window = window;
  DragAcceptFiles(window, TRUE);
#ifdef _WIN32
  {
    HICON bigIcon = createAppIcon(64);
    HICON smallIcon = createAppIcon(32);
    if (bigIcon) {
      SendMessageW(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigIcon));
      SetClassLongPtrW(window, GCLP_HICON, reinterpret_cast<LONG_PTR>(bigIcon));
    }
    if (smallIcon) {
      SendMessageW(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
      SetClassLongPtrW(window, GCLP_HICONSM, reinterpret_cast<LONG_PTR>(smallIcon));
    }
  }
#else
  if (auto* icon = createAppIcon(64)) {
    gtk_window_set_icon(GTK_WINDOW(window), icon);
    g_object_unref(icon);
  }
#endif

  if (!createDevice(window)) {
    const std::wstring message = widen(g_state.error.empty() ? "unknown error" : g_state.error);
    MessageBoxW(window, message.c_str(), L"Aegleum", MB_ICONERROR);
    releaseAll();
    return 1;
  }

  // Как в настольных вьюерах: открываемся на весь экран, а не маленьким окном.
  if (showCommand == SW_SHOWNORMAL || showCommand == SW_SHOWDEFAULT) {
    showCommand = SW_SHOWMAXIMIZED;
  }
  // Окно показываем ДО загрузки: иначе при открытии папки из командной
  // строки строка прогресса рисовалась бы в ещё не показанное окно.
#ifndef _WIN32
  if (!options.shots.empty()) { showCommand = SW_HIDE; g_state.quiet = true; }
#endif
  ShowWindow(window, showCommand);
  UpdateWindow(window);

  // Путь из командной строки или из перетаскивания на exe.
  bool opened = false;
  // Несколько путей в командной строке (ПАКС: «Открыть в другом окне» для
  // нескольких серий) или список в файле (--open-list): первый путь
  // открывается, остальные добавляются сериями в это же окно.
  std::vector<std::wstring> startupPaths;
  if (firstArgument == L"--open-list" && !secondArgument.empty()) {
    if (FILE* list = _wfopen(secondArgument.c_str(), L"rb")) {
      std::string body;
      char buffer[4096];
      std::size_t got = 0;
      while ((got = std::fread(buffer, 1, sizeof(buffer), list)) > 0) body.append(buffer, got);
      std::fclose(list);
#ifdef _WIN32
      DeleteFileW(secondArgument.c_str());
#endif
      if (body.size() >= 3 && static_cast<unsigned char>(body[0]) == 0xEF &&
          static_cast<unsigned char>(body[1]) == 0xBB &&
          static_cast<unsigned char>(body[2]) == 0xBF) {
        body.erase(0, 3);
      }
      std::size_t start = 0;
      while (start <= body.size()) {
        std::size_t end = body.find('\n', start);
        if (end == std::string::npos) end = body.size();
        std::string line = body.substr(start, end - start);
        while (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) startupPaths.push_back(widen(line));
        if (end == body.size()) break;
        start = end + 1;
      }
    }
  } else if (!firstArgument.empty()) {
    startupPaths.push_back(firstArgument);
    for (std::size_t i = 2; i < arguments.size(); ++i) {
      if (!arguments[i].empty()) startupPaths.push_back(arguments[i]);
    }
  }
#ifndef _WIN32
  for (auto& path : startupPaths) {
    if (g_ascii_strcasecmp(nativePath(path).extension().c_str(), ".zip") == 0) {
      path = unpackArchiveToTemp(path);
      if (path.empty()) return 2;
    }
  }
#endif
  if (!startupPaths.empty()) {
    const std::wstring& firstPath = startupPaths.front();
    if (startupPaths.size() == 1 && pet::isModuleResultPath(nativePath(firstPath))) {
      opened = openModuleResultFromBundle(firstPath);
    } else {
    beginLoadProgress(L"Открытие исследования");
    opened = openLocalStudyPath(firstPath);
    if (opened && startupPaths.size() > 1) {
      for (std::size_t i = 1; i < startupPaths.size(); ++i) {
        appendSeriesFromRoot(startupPaths[i]);
      }
      g_seriesPanel.visible = true;
      g_seriesPanel.selected = seriesPanelIndex(g_state.series.seriesInstanceUid);
    }
    endLoadProgress();
    }
  }
#ifndef _WIN32
  if (!opened && !startupPaths.empty() && !options.shots.empty()) return 2;
  if (!opened && (options.synthetic || !options.shots.empty())) {
    linuxDemoVolume();
    opened = true;
  }
  if (!options.fusion.empty()) {
    std::string error;
    if (!loadFusionSeries(options.fusion, error)) {
      showWarning(window, error, L"Aegleum: фьюжн");
      if (g_state.quiet) return 2;
    }
  }
  if (options.invert) toggleDisplayInvert();
  if (!options.shots.empty()) {
    const bool ok = linuxShots(window, options.shots);
    releaseAll();
    cleanupRegisteredTempFolders();
    return ok ? 0 : 1;
  }
  if (options.pacs) pacs_dialog::open(window);
#endif
  // Одна тихая фоновая проверка обновлений при обычном интерактивном запуске.
  // Скрытые служебные запуски (--shot-all и т.п.) помечены quiet и проверку не делают.
  if (!g_state.quiet) startUpdateCheck(window);

  if (!opened) showEmptyViewport();
  UpdateWindow(window);

  MSG message{};
  while (true) {
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      if (message.message == WM_QUIT) {
        releaseAll();
        cleanupRegisteredTempFolders();
        return 0;
      }
      TranslateMessage(&message);
      DispatchMessageW(&message);
      flushPendingCaptureRelease(window);
    }
    toolsTickLive();
    tickSeriesThumbs();
    if (g_vol3d.visible && g_vol3d.autoSpin) {
      g_state.mipYaw += 1.2;
      if (g_state.mipYaw >= 360.0) g_state.mipYaw -= 360.0;
      g_vol3d.interacting = true;  // keep interactive quality while spinning
      g_state.sliceDirty = true;
      g_allPanesDirty = true;
    } else if (g_vol3d.visible && g_vol3d.mode == 3 && !g_vol3d.interacting &&
               g_vol3d.cinematicSpp > 0 && g_vol3d.cinematicSpp < cinematicTier(g_vol3d.cinematicQuality).targetSpp &&
               g_state.cinematicShader) {
      g_state.sliceDirty = true;
      g_allPanesDirty = true;
    }
    if (!render(window)) Sleep(2);
    else if (g_vol3d.visible && g_vol3d.autoSpin) {
      // keep pumping frames while auto-spin is on
    }
  }
}
