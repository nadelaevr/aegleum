// Проверка compute-шейдера трассировки луча на программном растеризаторе WARP.
//
// Он есть на любом windows-latest, поэтому логика, которая обычно проверяется
// «глазами на видеокарте», здесь сверяется с процессорным эталоном: шейдер
// должен дать ту же картинку, что pet::renderMip, и непустой объёмный рендер.

// windows.h определяет макросы min/max, и от них ломается std::max/std::min
// в этом же файле. Без NOMINMAX MSVC не собирает тест.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <windows.h>

#include "trace_camera.hpp"
#include "trace_shader.hpp"
#include "volume_projection.hpp"

namespace {

int failures = 0;

void check(bool condition, const char* what) {
  if (!condition) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

struct ComRelease {
  template <typename T>
  void operator()(T* pointer) const {
    if (pointer) pointer->Release();
  }
};

template <typename T>
using Com = std::unique_ptr<T, ComRelease>;

std::string hrText(HRESULT hr) {
  char buffer[32];
  std::snprintf(buffer, sizeof(buffer), "0x%08lX", static_cast<unsigned long>(hr));
  return buffer;
}

}  // namespace

int main() {
  const int size = 32;
  // Линейное поле: трилинейная интерполяция воспроизводит его точно, поэтому
  // сравнение GPU с CPU проверяет именно лучи и шаг, а не точность весов
  // фильтра у конкретного драйвера.
  std::vector<float> linear(static_cast<std::size_t>(size) * size * size, 0.0f);
  // Сфера с резкой границей: на ней проверяется объёмный рендер и освещение.
  std::vector<float> sphere(static_cast<std::size_t>(size) * size * size, -1000.0f);
  for (int z = 0; z < size; ++z) {
    for (int y = 0; y < size; ++y) {
      for (int x = 0; x < size; ++x) {
        const std::size_t index = (static_cast<std::size_t>(z) * size + y) * size + x;
        linear[index] = static_cast<float>(100 + 8 * x + 4 * y + 2 * z);
        const double dx = x - 15.5;
        const double dy = y - 15.5;
        const double dz = z - 15.5;
        if (dx * dx + dy * dy + dz * dz < 80.0) sphere[index] = 400.0f;
      }
    }
  }
  const std::vector<float>& volume = sphere;

  // Эталон на процессоре — тот же объём, та же камера.
  pet::VolumeGeometry geometry;
  geometry.width = size;
  geometry.height = size;
  geometry.depth = size;
  geometry.spacingX = 1.0;
  geometry.spacingY = 1.0;
  geometry.spacingZ = 1.0;
  // Эталон на процессоре считается по линейному объёму: на нём сравнение не
  // зависит от точности весов фильтрации у драйвера.
  std::vector<std::int16_t> cpuVolume(linear.size());
  for (std::size_t i = 0; i < linear.size(); ++i) {
    cpuVolume[i] = static_cast<std::int16_t>(linear[i]);
  }

  pet_shader::TraceVolume traceVolume;
  traceVolume.width = size;
  traceVolume.height = size;
  traceVolume.depth = size;

  pet::MipParams mip;
  mip.width = 64;
  mip.height = 64;
  mip.yawDegrees = 25.0;
  mip.pitchDegrees = 15.0;
  mip.windowWidth = 1000.0;
  mip.windowLevel = -500.0;
  mip.threads = 1;
  std::vector<std::uint8_t> cpuMip;
  std::string error;
  check(pet::renderMip(cpuVolume.data(), geometry, mip, cpuMip, error), "CPU MIP renders");

  // --- D3D на WARP ---
  Com<ID3D11Device> device;
  Com<ID3D11DeviceContext> context;
  {
    ID3D11Device* rawDevice = nullptr;
    ID3D11DeviceContext* rawContext = nullptr;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                         D3D11_SDK_VERSION, &rawDevice, &level, &rawContext);
    check(SUCCEEDED(hr), "WARP device creates");
    if (FAILED(hr)) return 1;
    device.reset(rawDevice);
    context.reset(rawContext);
  }

  Com<ID3DBlob> code;
  Com<ID3DBlob> errors;
  {
    ID3DBlob* rawCode = nullptr;
    ID3DBlob* rawErrors = nullptr;
    const HRESULT hr = D3DCompile(pet_shader::kTraceShaderSource,
                                  std::strlen(pet_shader::kTraceShaderSource), "trace.hlsl",
                                  nullptr, nullptr, "CSTrace", "cs_5_0", 0, 0, &rawCode,
                                  &rawErrors);
    if (rawErrors) {
      std::printf("shader compiler: %s\n",
                  static_cast<const char*>(rawErrors->GetBufferPointer()));
    }
    check(SUCCEEDED(hr), "trace shader compiles");
    if (FAILED(hr)) {
      std::printf("D3DCompile failed: %s\n", hrText(hr).c_str());
      return 1;
    }
    code.reset(rawCode);
    errors.reset(rawErrors);
  }

  Com<ID3D11ComputeShader> shader;
  {
    ID3D11ComputeShader* raw = nullptr;
    const HRESULT hr = device->CreateComputeShader(code->GetBufferPointer(),
                                                   code->GetBufferSize(), nullptr, &raw);
    check(SUCCEEDED(hr), "compute shader creates");
    if (FAILED(hr)) return 1;
    shader.reset(raw);
  }

  // Объёмы в 3D-текстурах: так же, как их грузит вьюер (R32_FLOAT).
  auto makeVolume = [&](const std::vector<float>& data,
                        Com<ID3D11Texture3D>& texture,
                        Com<ID3D11ShaderResourceView>& view) -> bool {
    D3D11_TEXTURE3D_DESC desc{};
    desc.Width = static_cast<UINT>(size);
    desc.Height = static_cast<UINT>(size);
    desc.Depth = static_cast<UINT>(size);
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R32_FLOAT;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = data.data();
    init.SysMemPitch = static_cast<UINT>(size) * sizeof(float);
    init.SysMemSlicePitch = static_cast<UINT>(size * size) * sizeof(float);
    ID3D11Texture3D* raw = nullptr;
    if (FAILED(device->CreateTexture3D(&desc, &init, &raw))) return false;
    texture.reset(raw);
    D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
    viewDesc.Format = DXGI_FORMAT_R32_FLOAT;
    viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
    viewDesc.Texture3D.MipLevels = 1;
    ID3D11ShaderResourceView* rawView = nullptr;
    if (FAILED(device->CreateShaderResourceView(texture.get(), &viewDesc, &rawView))) return false;
    view.reset(rawView);
    return true;
  };

  Com<ID3D11Texture3D> sphereTexture;
  Com<ID3D11ShaderResourceView> sphereView;
  Com<ID3D11Texture3D> linearTexture;
  Com<ID3D11ShaderResourceView> linearView;
  check(makeVolume(sphere, sphereTexture, sphereView), "sphere volume creates");
  check(makeVolume(linear, linearTexture, linearView), "linear volume creates");
  if (!sphereView || !linearView) return 1;

  Com<ID3D11SamplerState> sampler;
  {
    D3D11_SAMPLER_DESC desc{};
    desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    desc.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11SamplerState* raw = nullptr;
    check(SUCCEEDED(device->CreateSamplerState(&desc, &raw)), "sampler creates");
    sampler.reset(raw);
  }

  Com<ID3D11Buffer> constantBuffer;
  {
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = sizeof(pet_shader::TraceParams);
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ID3D11Buffer* raw = nullptr;
    check(SUCCEEDED(device->CreateBuffer(&desc, nullptr, &raw)), "constant buffer creates");
    constantBuffer.reset(raw);
  }

  const UINT outputWidth = 64;
  const UINT outputHeight = 64;
  Com<ID3D11Texture2D> outputTexture;
  Com<ID3D11UnorderedAccessView> outputView;
  {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = outputWidth;
    desc.Height = outputHeight;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* raw = nullptr;
    check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &raw)), "output texture creates");
    if (!raw) return 1;
    outputTexture.reset(raw);
    ID3D11UnorderedAccessView* rawView = nullptr;
    check(SUCCEEDED(device->CreateUnorderedAccessView(outputTexture.get(), nullptr, &rawView)),
          "output UAV creates");
    outputView.reset(rawView);
  }

  Com<ID3D11Texture2D> staging;
  {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = outputWidth;
    desc.Height = outputHeight;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* raw = nullptr;
    check(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &raw)), "staging texture creates");
    staging.reset(raw);
  }

  auto runTrace = [&](const pet_shader::TraceView& view, ID3D11ShaderResourceView* source,
                      std::vector<float>& pixels) -> bool {
    pet_shader::TraceParams params{};
    if (!pet_shader::buildTraceParams(traceVolume, view, params)) {
      check(false, "trace params build");
      return false;
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(constantBuffer.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
      check(false, "constant buffer maps");
      return false;
    }
    std::memcpy(mapped.pData, &params, sizeof(params));
    context->Unmap(constantBuffer.get(), 0);

    context->CSSetShader(shader.get(), nullptr, 0);
    ID3D11Buffer* buffers[1] = {constantBuffer.get()};
    context->CSSetConstantBuffers(0, 1, buffers);
    ID3D11ShaderResourceView* views[1] = {source};
    context->CSSetShaderResources(0, 1, views);
    ID3D11SamplerState* samplers[1] = {sampler.get()};
    context->CSSetSamplers(0, 1, samplers);
    ID3D11UnorderedAccessView* uavs[1] = {outputView.get()};
    context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
    context->Dispatch((outputWidth + 7) / 8, (outputHeight + 7) / 8, 1);

    ID3D11UnorderedAccessView* none = nullptr;
    context->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
    context->CSSetShader(nullptr, nullptr, 0);
    context->CopyResource(staging.get(), outputTexture.get());

    D3D11_MAPPED_SUBRESOURCE read{};
    if (FAILED(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &read))) {
      check(false, "staging maps");
      return false;
    }
    pixels.assign(static_cast<std::size_t>(outputWidth) * outputHeight * 4, 0.0f);
    for (UINT y = 0; y < outputHeight; ++y) {
      const float* row = reinterpret_cast<const float*>(
          static_cast<const std::uint8_t*>(read.pData) + static_cast<std::size_t>(y) * read.RowPitch);
      std::memcpy(pixels.data() + static_cast<std::size_t>(y) * outputWidth * 4, row,
                  static_cast<std::size_t>(outputWidth) * 4 * sizeof(float));
    }
    context->Unmap(staging.get(), 0);
    return true;
  };

  // --- MIP: сверяем с процессором ---
  {
    pet_shader::TraceView view;
    view.width = static_cast<int>(outputWidth);
    view.height = static_cast<int>(outputHeight);
    view.yawDegrees = 25.0;
    view.pitchDegrees = 15.0;
    view.windowWidth = 1000.0;
    view.windowLevel = -500.0;
    view.mode = 0;
    std::vector<float> pixels;
    if (runTrace(view, linearView.get(), pixels) && cpuMip.size() == static_cast<std::size_t>(outputWidth) * outputHeight) {
      double totalDifference = 0.0;
      int maximumDifference = 0;
      int compared = 0;
      for (UINT y = 0; y < outputHeight; ++y) {
        for (UINT x = 0; x < outputWidth; ++x) {
          const float shaderValue = pixels[(static_cast<std::size_t>(y) * outputWidth + x) * 4];
          const int expected = cpuMip[static_cast<std::size_t>(y) * outputWidth + x];
          const int actual = static_cast<int>(std::lround(shaderValue * 255.0));
          const int difference = std::abs(actual - expected);
          maximumDifference = std::max(maximumDifference, difference);
          totalDifference += difference;
          ++compared;
        }
      }
      const double meanDifference = compared > 0 ? totalDifference / compared : 1000.0;
      std::printf("MIP: среднее расхождение %.2f, максимум %d\n", meanDifference,
                  maximumDifference);
      int closePixels = 0;
      for (UINT y = 0; y < outputHeight; ++y) {
        for (UINT x = 0; x < outputWidth; ++x) {
          const float shaderValue = pixels[(static_cast<std::size_t>(y) * outputWidth + x) * 4];
          const int expected = cpuMip[static_cast<std::size_t>(y) * outputWidth + x];
          const int actual = static_cast<int>(std::lround(shaderValue * 255.0));
          if (std::abs(actual - expected) <= 8) ++closePixels;
        }
      }
      const double closeRatio = compared > 0 ? static_cast<double>(closePixels) / compared : 0.0;
      check(meanDifference < 3.0, "GPU MIP matches CPU on average");
      check(closeRatio > 0.98, "GPU MIP matches CPU per pixel");
    }
  }

  // --- MIP по слою: толщина и сдвиг обязаны менять проекцию ---
  {
    pet_shader::TraceView thin;
    thin.width = static_cast<int>(outputWidth);
    thin.height = static_cast<int>(outputHeight);
    thin.yawDegrees = 25.0;
    thin.pitchDegrees = 15.0;
    thin.windowWidth = 500.0;
    thin.windowLevel = 320.0;
    thin.mode = 0;
    thin.stepMm = 1.0;
    thin.slabMm = 1.0;
    pet_shader::TraceParams thinParams{};
    check(pet_shader::buildTraceParams(traceVolume, thin, thinParams) &&
              std::fabs(thinParams.extra[1] - 1.0f) < 0.01f,
          "MIP slab thickness reaches the shader");
    std::vector<float> thinPixels;
    if (runTrace(thin, linearView.get(), thinPixels)) {
      pet_shader::TraceView thick = thin;
      thick.slabMm = 100.0;
      std::vector<float> thickPixels;
      if (runTrace(thick, linearView.get(), thickPixels)) {
        double difference = 0.0;
        for (std::size_t i = 0; i < thinPixels.size(); i += 4) {
          difference += std::fabs(thinPixels[i] - thickPixels[i]);
        }
        difference /= static_cast<double>(outputWidth) * outputHeight;
        std::printf("MIP slab: расхождение тонкого и толстого слоя %.4f\n", difference);
        check(difference > 0.005, "MIP slab changes the projection");
      }
      pet_shader::TraceView shifted = thin;
      shifted.slabOffsetMm = 20.0;
      std::vector<float> shiftedPixels;
      if (runTrace(shifted, linearView.get(), shiftedPixels)) {
        double difference = 0.0;
        for (std::size_t i = 0; i < thinPixels.size(); i += 4) {
          difference += std::fabs(thinPixels[i] - shiftedPixels[i]);
        }
        difference /= static_cast<double>(outputWidth) * outputHeight;
        check(difference > 0.005, "MIP slab offset moves the slab");
      }
    }
  }

  // --- VR: должен дать непустую освещённую картинку ---
  {
    pet_shader::TraceView view;
    view.width = static_cast<int>(outputWidth);
    view.height = static_cast<int>(outputHeight);
    view.yawDegrees = 25.0;
    view.pitchDegrees = 15.0;
    view.windowWidth = 1000.0;
    view.windowLevel = -500.0;
    view.mode = 1;
    view.stepMm = 1.0;
    std::vector<float> pixels;
    if (runTrace(view, sphereView.get(), pixels)) {
      double sum = 0.0;
      int lit = 0;
      double coloured = 0.0;
      for (std::size_t i = 0; i < pixels.size(); i += 4) {
        const double value = pixels[i] + pixels[i + 1] + pixels[i + 2];
        sum += value;
        if (value > 0.02) ++lit;
        coloured += std::fabs(pixels[i] - pixels[i + 1]);
      }
      std::printf("VR: сумма %.1f, освещённых пикселей %d\n", sum, lit);
      check(lit > 100, "GPU VR has lit pixels");
      check(sum > 10.0, "GPU VR has signal");
      // Clinical shaded VR presets (Bone=0, CTA=1, Glass=4) should produce distinct output.
      pet_shader::TraceView cta = view;
      cta.windowWidth = 1500.0;
      cta.windowLevel = 250.0;
      cta.colourMap = 1;
      std::vector<float> ctaPixels;
      if (runTrace(cta, sphereView.get(), ctaPixels)) {
        double ctaColour = 0.0;
        for (std::size_t i = 0; i < ctaPixels.size(); i += 4) {
          ctaColour += std::fabs(ctaPixels[i] - ctaPixels[i + 2]);
        }
        check(ctaColour > 0.5, "GPU VR CTA preset is coloured");
      }
      pet_shader::TraceView glass = view;
      glass.windowWidth = 1500.0;
      glass.windowLevel = 250.0;
      glass.colourMap = 4;
      std::vector<float> glassPixels;
      if (runTrace(glass, sphereView.get(), glassPixels)) {
        double difference = 0.0;
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
          difference += std::fabs(pixels[i] - glassPixels[i]) +
                        std::fabs(pixels[i + 1] - glassPixels[i + 1]);
        }
        check(difference > 0.5, "GPU VR Glass preset differs from Bone");
      }
    }
  }

  if (failures == 0) {
    std::printf("trace_shader_test: ok\n");
    return 0;
  }
  std::printf("trace_shader_test: %d failure(s)\n", failures);
  return 1;
}
