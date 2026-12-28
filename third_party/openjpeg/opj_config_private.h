/* Файл обычно генерирует CMake; для вьюера нужны только базовые вещи. */
#define OPJ_PACKAGE_VERSION "2.5.0"

/* На Windows (MSVC и MinGW) есть _aligned_malloc, posix_memalign там нет. */
#if defined(_WIN32)
#define OPJ_HAVE__ALIGNED_MALLOC
#else
#define OPJ_HAVE_POSIX_MEMALIGN
#endif

#if !defined(_POSIX_C_SOURCE) && defined(OPJ_HAVE_POSIX_MEMALIGN)
#define _POSIX_C_SOURCE 200112L
#endif

#define OPJ_HAVE_STDINT_H
