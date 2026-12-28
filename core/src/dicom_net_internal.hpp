#pragma once
// Внутренняя кухня DIMSE: PDU, элементы набора данных, ассоциация.
// Не public API: включается только core/src/dicom_net*.cpp.

#include "dicom_net.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace pet {
namespace pacs_detail {

constexpr const char* kApplicationContext = "1.2.840.10008.3.1.1.1";
constexpr const char* kImplicitLe = "1.2.840.10008.1.2";
constexpr const char* kExplicitLe = "1.2.840.10008.1.2.1";
constexpr const char* kVerification = "1.2.840.10008.1.1";
constexpr const char* kStudyRootFind = "1.2.840.10008.5.1.4.1.2.2.1";
constexpr const char* kPatientRootFind = "1.2.840.10008.5.1.4.1.2.1.1";
constexpr const char* kStudyRootMove = "1.2.840.10008.5.1.4.1.2.2.2";
constexpr const char* kImplementationClass = "1.2.826.0.1.3680043.10.1077";
constexpr std::uint16_t kStatusSuccess = 0x0000;
constexpr std::uint16_t kStatusPending = 0xFF00;
constexpr std::uint16_t kStatusWarning = 0xB000;
constexpr std::size_t kMaxPdu = 16384;
constexpr std::size_t kPdvOverhead = 6 + 6;  // заголовок PDU + заголовок PDV

inline const std::vector<std::string>& storageClasses() {
  static const std::vector<std::string> classes = {
      "1.2.840.10008.5.1.4.1.1.2",    // CT Image Storage
      "1.2.840.10008.5.1.4.1.1.4",    // MR Image Storage
      "1.2.840.10008.5.1.4.1.1.128",  // PET Image Storage
      "1.2.840.10008.5.1.4.1.1.7",    // Secondary Capture
      "1.2.840.10008.5.1.4.1.1.1.1",  // Enhanced CT (усечённо, как Storage)
  };
  return classes;
}

inline bool isStorageClass(const std::string& uid) {
  // PS3.4 Annex B: стандартные Storage SOP Classes живут в префиксе
  // 1.2.840.10008.5.1.4.1.1.* (CT, MR, PT, CR, DX, US, NM, SC, SR, PR и др.).
  // Узкий список раньше отвергал CR/US/NM от PACS_A и рвал C-MOVE кодом 0xC005.
  if (uid.rfind("1.2.840.10008.5.1.4.1.1.", 0) == 0) return true;
  const auto& classes = storageClasses();
  return std::find(classes.begin(), classes.end(), uid) != classes.end();
}

inline bool isSupportedTransferSyntax(const std::string& uid) {
  return uid == kExplicitLe || uid == kImplicitLe ||
         uid == "1.2.840.10008.1.2.4.50" ||  // JPEG Baseline
         uid == "1.2.840.10008.1.2.4.51" ||  // JPEG Extended
         uid == "1.2.840.10008.1.2.4.57" ||  // JPEG Lossless
         uid == "1.2.840.10008.1.2.4.70" ||  // JPEG Lossless First-Order
         uid == "1.2.840.10008.1.2.4.80" ||  // JPEG-LS Lossless
         uid == "1.2.840.10008.1.2.4.81" ||  // JPEG-LS Near-Lossless
         uid == "1.2.840.10008.1.2.4.90" ||  // JPEG 2000 Lossless
         uid == "1.2.840.10008.1.2.4.91" ||  // JPEG 2000
         uid == "1.2.840.10008.1.2.5";       // RLE Lossless
}

#ifdef _WIN32
using SockLen = int;
using SocketHandle = SOCKET;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
#else
using SockLen = socklen_t;
using SocketHandle = int;
constexpr SocketHandle kInvalidSocket = -1;
#endif

inline void closeSocket(SocketHandle socket) {
#ifdef _WIN32
  closesocket(socket);
#else
  close(socket);
#endif
}

inline void setTimeouts(SocketHandle socket) {
#ifdef _WIN32
  DWORD ms = 15000;
  setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
  setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ms), sizeof(ms));
#else
  timeval timeout{15, 0};
  setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  setsockopt(socket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
#endif
}

inline bool sendAll(SocketHandle socket, const std::uint8_t* data, std::size_t size) {
  std::size_t sent = 0;
  while (sent < size) {
#ifdef _WIN32
    const int n = send(socket, reinterpret_cast<const char*>(data + sent),
                       static_cast<int>(std::min<std::size_t>(size - sent, INT_MAX)), 0);
#else
    const ssize_t n = send(socket, data + sent, size - sent, MSG_NOSIGNAL);
#endif
    if (n <= 0) return false;
    sent += static_cast<std::size_t>(n);
  }
  return true;
}

inline bool recvAll(SocketHandle socket, std::uint8_t* data, std::size_t size) {
  std::size_t got = 0;
  while (got < size) {
#ifdef _WIN32
    const int n = recv(socket, reinterpret_cast<char*>(data + got),
                       static_cast<int>(std::min<std::size_t>(size - got, INT_MAX)), 0);
#else
    const ssize_t n = recv(socket, data + got, size - got, 0);
#endif
    if (n <= 0) return false;
    got += static_cast<std::size_t>(n);
  }
  return true;
}

inline void putU16(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
  out.push_back(static_cast<std::uint8_t>(value >> 8));
}
inline void putU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}
inline std::uint16_t u16le(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}
inline void putU16be(std::vector<std::uint8_t>& out, std::uint16_t value) {
  out.push_back(static_cast<std::uint8_t>(value >> 8));
  out.push_back(static_cast<std::uint8_t>(value & 0xFF));
}
inline void putU32be(std::vector<std::uint8_t>& out, std::uint32_t value) {
  for (int i = 3; i >= 0; --i) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}
inline std::uint16_t u16be(const std::uint8_t* p) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}
inline std::uint32_t u32le(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}
inline std::uint32_t u32be(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

struct Element {
  std::uint16_t group = 0;
  std::uint16_t element = 0;
  std::string vr;
  std::vector<std::uint8_t> value;
};

inline std::string trim(const std::string& text) {
  std::string out = text;
  while (!out.empty() && (out.back() == '\0' || out.back() == ' ')) out.pop_back();
  return out;
}

inline std::string elementText(const Element& element) {
  return trim(std::string(element.value.begin(), element.value.end()));
}

inline std::uint16_t elementU16(const Element& element) {
  return element.value.size() >= 2 ? u16le(element.value.data()) : 0;
}

inline const Element* findElement(const std::vector<Element>& elements, std::uint16_t group,
                                  std::uint16_t element) {
  for (const Element& item : elements) {
    if (item.group == group && item.element == element) return &item;
  }
  return nullptr;
}

inline std::string textOf(const std::vector<Element>& elements, std::uint16_t group,
                          std::uint16_t element) {
  const Element* found = findElement(elements, group, element);
  return found ? elementText(*found) : std::string();
}

inline std::uint16_t u16Of(const std::vector<Element>& elements, std::uint16_t group,
                           std::uint16_t element) {
  const Element* found = findElement(elements, group, element);
  return found ? elementU16(*found) : 0;
}

// Элемент в Explicit VR LE: текст дополняется до чётной длины (UI — нулём).
inline void appendExplicit(std::vector<std::uint8_t>& out, std::uint16_t group,
                           std::uint16_t element, const char* vr, const std::string& value) {
  putU16(out, group);
  putU16(out, element);
  const std::string type(vr);
  out.insert(out.end(), type.begin(), type.end());
  std::vector<std::uint8_t> bytes(value.begin(), value.end());
  const bool binary = type == "OB" || type == "OW" || type == "OF" || type == "OD" ||
                      type == "OL" || type == "OV" || type == "UN";
  if (bytes.size() % 2 != 0) bytes.push_back(type == "UI" || binary ? '\0' : ' ');
  const bool longForm = type == "OB" || type == "OW" || type == "OF" || type == "SQ" ||
                        type == "UT" || type == "UN" || type == "OD" || type == "OL" ||
                        type == "OV" || type == "UR" || type == "UC";
  if (longForm) {
    putU16(out, 0);
    putU32(out, static_cast<std::uint32_t>(bytes.size()));
  } else {
    putU16(out, static_cast<std::uint16_t>(bytes.size()));
  }
  out.insert(out.end(), bytes.begin(), bytes.end());
}

inline std::vector<std::uint8_t> encodeImplicit(const std::vector<Element>& elements) {
  std::vector<std::uint8_t> out;
  for (const Element& element : elements) {
    putU16(out, element.group);
    putU16(out, element.element);
    putU32(out, static_cast<std::uint32_t>(element.value.size()));
    out.insert(out.end(), element.value.begin(), element.value.end());
  }
  return out;
}

// Разбор верхнего уровня набора данных: Implicit (командный набор) или
// Explicit VR LE. Вложенные последовательности пропускаются целиком.
inline std::vector<Element> parseElements(const std::uint8_t* data, std::size_t size,
                                          bool explicitVr) {
  std::vector<Element> out;
  std::size_t pos = 0;
  std::size_t guard = 0;
  while (pos + 8 <= size && guard++ < 200000) {
    const std::uint16_t group = u16le(data + pos);
    const std::uint16_t element = u16le(data + pos + 2);
    std::string vr;
    std::size_t header = 8;
    std::uint32_t length = u32le(data + pos + 4);
    if (explicitVr) {
      vr.assign(reinterpret_cast<const char*>(data + pos + 4), 2);
      const bool longForm = vr == "OB" || vr == "OW" || vr == "OF" || vr == "SQ" ||
                            vr == "UT" || vr == "UN" || vr == "OD" || vr == "OL" ||
                            vr == "OV" || vr == "UR" || vr == "UC";
      header = longForm ? 12 : 8;
      length = longForm ? u32le(data + pos + 8) : u16le(data + pos + 6);
    }
    const bool undefined = length == 0xFFFFFFFFu;
    if (undefined) {
      // Идём до разделителя последовательности, не разбирая вложенность.
      std::size_t p = pos + header;
      std::size_t inner = 0;
      while (p + 8 <= size && inner++ < 200000) {
        if (u16le(data + p) == 0xFFFE && u16le(data + p + 2) == 0xE0DD) {
          p += 8;
          break;
        }
        const std::uint32_t itemLength = u32le(data + p + 4);
        p += itemLength == 0xFFFFFFFFu ? 8 : 8 + itemLength;
        if (p > size) break;
      }
      Element item{group, element, vr, {}};
      out.push_back(item);
      pos = std::min(p, size);
      continue;
    }
    if (pos + header + length > size) break;
    Element item{group, element, vr,
                 std::vector<std::uint8_t>(data + pos + header, data + pos + header + length)};
    out.push_back(item);
    pos += header + length;
  }
  return out;
}

inline void appendAssocItem(std::vector<std::uint8_t>& out, std::uint8_t type,
                            const std::vector<std::uint8_t>& body) {
  out.push_back(type);
  out.push_back(0);
  // Длина пункта ассоциации — big-endian, как все поля PDU (PS3.8, 9.3).
  putU16be(out, static_cast<std::uint16_t>(body.size()));
  out.insert(out.end(), body.begin(), body.end());
}

inline std::vector<std::uint8_t> uidItem(std::uint8_t type, const std::string& uid) {
  return std::vector<std::uint8_t>(uid.begin(), uid.end());
}

// Текстовые пункты ассоциации (Implementation Version Name) добиваются
// пробелом: нулевой паддинг строгие узлы считают управляющим символом.
inline void appendAssocText(std::vector<std::uint8_t>& out, std::uint8_t type,
                            const std::string& text) {
  std::vector<std::uint8_t> bytes(text.begin(), text.end());
  if (bytes.size() % 2 != 0) bytes.push_back(' ');
  appendAssocItem(out, type, bytes);
}

inline void appendUidItem(std::vector<std::uint8_t>& out, std::uint8_t type,
                          const std::string& uid) {
  // Значения пунктов ассоциации (UID, имена) обязаны иметь чётную длину;
  // нечётный UID добивается нулём. Без этого строгие узлы рвут ассоциацию.
  std::vector<std::uint8_t> bytes(uid.begin(), uid.end());
  if (bytes.size() % 2 != 0) bytes.push_back(0);
  appendAssocItem(out, type, bytes);
}

struct Context {
  std::string sopClass;
  std::uint8_t id = 1;
  std::string transferSyntax = kExplicitLe;
};

class Association {
 public:
  SocketHandle socket = kInvalidSocket;
  std::uint32_t maxPdu = kMaxPdu;
  std::vector<Context> contexts;

  ~Association() {
    if (socket != kInvalidSocket) closeSocket(socket);
  }

  bool sendPdu(std::uint8_t type, const std::vector<std::uint8_t>& body, std::string& error) {
    std::vector<std::uint8_t> out;
    out.push_back(type);
    out.push_back(0);
    std::uint32_t length = static_cast<std::uint32_t>(body.size());
    out.push_back(static_cast<std::uint8_t>(length >> 24));
    out.push_back(static_cast<std::uint8_t>(length >> 16));
    out.push_back(static_cast<std::uint8_t>(length >> 8));
    out.push_back(static_cast<std::uint8_t>(length));
    out.insert(out.end(), body.begin(), body.end());
    if (!sendAll(socket, out.data(), out.size())) {
      error = "PDU send failed";
      return false;
    }
    return true;
  }

  bool readPdu(std::uint8_t& type, std::vector<std::uint8_t>& body, std::string& error) {
    std::uint8_t header[6]{};
    if (!recvAll(socket, header, 6)) {
      error = "connection closed while reading PDU header";
      return false;
    }
    type = header[0];
    const std::uint32_t length = u32be(header + 2);
    if (length > 16ull * 1024 * 1024) {
      error = "PDU too large";
      return false;
    }
    body.resize(length);
    if (length > 0 && !recvAll(socket, body.data(), body.size())) {
      error = "connection closed while reading PDU body";
      return false;
    }
    return true;
  }

  bool connectAsScu(const PacsNode& node, const std::string& localAe,
                    const std::vector<std::string>& sopClasses, std::string& error,
                    const std::string& requestedSyntax = {}) {
#ifdef _WIN32
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
      error = "WSAStartup failed";
      return false;
    }
#endif
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    if (getaddrinfo(node.host.c_str(), std::to_string(node.port).c_str(), &hints, &result) != 0 ||
        result == nullptr) {
      error = "cannot resolve " + node.host;
      return false;
    }
    socket = ::socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    if (socket == kInvalidSocket) {
      freeaddrinfo(result);
      error = "cannot create socket";
      return false;
    }
    const bool connected =
        ::connect(socket, result->ai_addr, static_cast<int>(result->ai_addrlen)) == 0;
    freeaddrinfo(result);
    if (!connected) {
      error = "cannot connect to " + node.host + ":" + std::to_string(node.port);
      return false;
    }
    setTimeouts(socket);

    std::vector<std::uint8_t> body;
    putU16be(body, 0x0001);  // protocol version — big-endian
    putU16be(body, 0x0000);
    // AE-заголовки дополняются пробелами до 16 байт (PS3.8): NUL-паддинг
    // строгие узлы считают недопустимым параметром и отвечают A-ABORT.
    std::array<char, 16> called{};
    std::array<char, 16> calling{};
    called.fill(' ');
    calling.fill(' ');
    std::memcpy(called.data(), node.aeTitle.data(),
                std::min<std::size_t>(16, node.aeTitle.size()));
    std::memcpy(calling.data(), localAe.data(), std::min<std::size_t>(16, localAe.size()));
    body.insert(body.end(), called.begin(), called.end());
    body.insert(body.end(), calling.begin(), calling.end());
    for (int i = 0; i < 32; ++i) body.push_back(0);

    appendUidItem(body, 0x10, kApplicationContext);
    std::uint8_t id = 1;
    std::vector<std::pair<std::uint8_t, std::string>> requested;
    for (const std::string& sopClass : sopClasses) {
      std::vector<std::uint8_t> context;
      context.push_back(id);
      for (int i = 0; i < 3; ++i) context.push_back(0);
      std::vector<std::uint8_t> sub;
      appendUidItem(sub, 0x30, sopClass);
      if (!requestedSyntax.empty()) {
        appendUidItem(sub, 0x40, requestedSyntax);
      } else {
        appendUidItem(sub, 0x40, kExplicitLe);
        appendUidItem(sub, 0x40, kImplicitLe);
      }
      context.insert(context.end(), sub.begin(), sub.end());
      appendAssocItem(body, 0x20, context);
      requested.emplace_back(context[0], sopClass);
      id = static_cast<std::uint8_t>(id + 2);
    }
    std::vector<std::uint8_t> user;
    // Maximum Length в User Information — 4 байта big-endian, как все
    // числовые поля PDU.
    std::vector<std::uint8_t> maxLength;
    maxLength.push_back(static_cast<std::uint8_t>((kMaxPdu >> 24) & 0xFF));
    maxLength.push_back(static_cast<std::uint8_t>((kMaxPdu >> 16) & 0xFF));
    maxLength.push_back(static_cast<std::uint8_t>((kMaxPdu >> 8) & 0xFF));
    maxLength.push_back(static_cast<std::uint8_t>(kMaxPdu & 0xFF));
    appendAssocItem(user, 0x51, maxLength);
    appendUidItem(user, 0x52, kImplementationClass);
    appendAssocText(user, 0x55, std::string("PETVIEWER_1"));
    appendAssocItem(body, 0x50, user);
    if (!sendPdu(0x01, body, error)) return false;

    std::uint8_t type = 0;
    std::vector<std::uint8_t> reply;
    if (!readPdu(type, reply, error)) return false;
    if (type == 0x03) {
      error = "association rejected by " + node.aeTitle;
      return false;
    }
    if (type != 0x02) {
      char hex[64] = {0};
      std::snprintf(hex, sizeof(hex), "%02x %02x %02x %02x %02x %02x",
                    reply.size() > 0 ? reply[0] : 0, reply.size() > 1 ? reply[1] : 0,
                    reply.size() > 2 ? reply[2] : 0, reply.size() > 3 ? reply[3] : 0,
                    reply.size() > 4 ? reply[4] : 0, reply.size() > 5 ? reply[5] : 0);
      error = "unexpected PDU 0x" + std::to_string(static_cast<int>(type)) +
              " in response to A-ASSOCIATE-RQ (" + hex + ")";
      return false;
    }
    parseAcceptedContexts(reply, requested);
    if (contexts.empty()) {
      error = "no presentation context accepted by " + node.aeTitle;
      return false;
    }
    return true;
  }

  void parseAcceptedContexts(const std::vector<std::uint8_t>& body,
                             const std::vector<std::pair<std::uint8_t, std::string>>& requested) {
    std::size_t pos = 68;  // фиксированная часть A-ASSOCIATE
    while (pos + 4 <= body.size()) {
      const std::uint8_t type = body[pos];
      const std::size_t length = u16be(body.data() + pos + 2);
      const std::size_t end = std::min(body.size(), pos + 4 + length);
      if (type == 0x21 && length >= 4) {
        Context context;
        context.id = body[pos + 4];
        const std::uint8_t result = body[pos + 6];
        std::size_t p = pos + 8;
        while (p + 4 <= end) {
          const std::uint8_t subType = body[p];
          const std::size_t subLength = u16be(body.data() + p + 2);
          if (subType == 0x40 && subLength > 0) {
            context.transferSyntax.assign(reinterpret_cast<const char*>(body.data() + p + 4),
                                          subLength);
            while (!context.transferSyntax.empty() &&
                   (context.transferSyntax.back() == '\0' || context.transferSyntax.back() == ' ')) {
              context.transferSyntax.pop_back();
            }
          }
          p += 4 + subLength;
        }
        for (const auto& item : requested) {
          if (item.first == context.id) context.sopClass = item.second;
        }
        if (result == 0) contexts.push_back(context);
      } else if (type == 0x50) {
        std::size_t p = pos + 4;
        while (p + 4 <= end) {
          const std::uint8_t subType = body[p];
          const std::size_t subLength = u16be(body.data() + p + 2);
          if (subType == 0x51 && subLength >= 4) {
            maxPdu = std::min<std::uint32_t>(kMaxPdu, u32be(body.data() + p + 4));
          }
          p += 4 + subLength;
        }
      }
      pos = end;
    }
  }

  const Context* contextFor(const std::string& sopClass) const {
    for (const Context& context : contexts) {
      if (context.sopClass == sopClass) return &context;
    }
    return nullptr;
  }

  bool release(std::string& error) {
    // PS3.8 9.3.6: A-RELEASE-RQ несёт 4 зарезервированных нулевых байта.
    // С пустым телом Jemys Medical (PACS_A/W/C) его игнорируют и висят 15 с.
    sendPdu(0x05, {0, 0, 0, 0}, error);
    std::uint8_t type = 0;
    std::vector<std::uint8_t> body;
    if (readPdu(type, body, error)) return true;
    // A-RELEASE-RP может не прийти, если узел сразу закрыл соединение.
    error.clear();
    return true;
  }

  bool sendDimse(std::uint8_t pcid, const std::vector<std::uint8_t>& command,
                 const std::vector<std::uint8_t>* dataset, std::string& error) {
    if (!sendPdv(pcid, true, true, command.data(), command.size(), error)) return false;
    if (dataset != nullptr && !dataset->empty()) {
      const std::size_t chunk = std::max<std::size_t>(1024, maxPdu - kPdvOverhead);
      std::size_t offset = 0;
      while (offset < dataset->size()) {
        const std::size_t bytes = std::min(chunk, dataset->size() - offset);
        const bool last = offset + bytes >= dataset->size();
        if (!sendPdv(pcid, false, last, dataset->data() + offset, bytes, error)) return false;
        offset += bytes;
      }
    }
    return true;
  }

  // PS3.8: бит 0 заголовка PDV — командный набор, бит 1 — последний фрагмент.
  // Перепутанные биты делали набор данных «продолжением команды», и строгие
  // SCP отвечали A900 «Identifier does not match SOP Class».
  bool sendPdv(std::uint8_t pcid, bool command, bool last, const std::uint8_t* data,
               std::size_t size, std::string& error) {
    std::vector<std::uint8_t> body;
    putU32be(body, static_cast<std::uint32_t>(size + 2));
    body.push_back(pcid);
    body.push_back(static_cast<std::uint8_t>((command ? 0x01 : 0x00) | (last ? 0x02 : 0x00)));
    body.insert(body.end(), data, data + size);
    return sendPdu(0x04, body, error);
  }

  bool readDimse(std::vector<Element>& command, std::vector<std::uint8_t>& dataset,
                 std::uint8_t& pcid, std::string& error) {
    command.clear();
    dataset.clear();
    std::vector<std::uint8_t> commandBytes;
    bool commandDone = false;
    bool datasetDone = false;
    std::size_t guard = 0;
    while (guard++ < 200000) {
      std::uint8_t type = 0;
      std::vector<std::uint8_t> body;
      if (!readPdu(type, body, error)) return false;
      if (type == 0x05) {
        // A-RELEASE-RQ: отвечаем A-RELEASE-RP и завершаем соединение.
        // Без ответа строгие PACS ждут таймаут и не открывают следующую
        // C-STORE-ассоциацию — исследование обрывалось на первом срезе.
        sendPdu(0x06, {0, 0, 0, 0}, error);
        error = "association released";
        return false;
      }
      if (type == 0x06 || type == 0x07) {
        std::string detail;
        if (type == 0x07 && body.size() >= 4) {
          detail = " source=" + std::to_string(static_cast<int>(body[2])) +
                   " reason=" + std::to_string(static_cast<int>(body[3]));
        }
        error = "association closed during DIMSE (PDU 0x" +
                std::to_string(static_cast<int>(type)) + detail + ")";
        return false;
      }
      if (type != 0x04) continue;
      std::size_t pos = 0;
      while (pos + 6 <= body.size()) {
        const std::size_t length = u32be(body.data() + pos);
        if (pos + 4 + length > body.size() || length < 2) break;
        pcid = body[pos + 4];
        const std::uint8_t control = body[pos + 5];
        const std::uint8_t* payload = body.data() + pos + 6;
        const std::size_t bytes = length - 2;
        const bool isCommand = (control & 0x01) != 0;
        const bool isLast = (control & 0x02) != 0;
        if (isCommand) {
          commandBytes.insert(commandBytes.end(), payload, payload + bytes);
          if (isLast) commandDone = true;
        } else {
          dataset.insert(dataset.end(), payload, payload + bytes);
          if (isLast) datasetDone = true;
        }
        pos += 4 + length;
      }
      if (commandDone) {
        command = parseElements(commandBytes.data(), commandBytes.size(), false);
        if (command.empty()) {
          error = "empty command set";
          return false;
        }
        // 0x0101 в (0000,0800) — набора данных нет; иначе ждём последний PDV.
        if (u16Of(command, 0x0000, 0x0800) == 0x0101 || datasetDone) return true;
      }
    }
    error = "DIMSE message incomplete";
    return false;
  }
};

inline void addCommandElement(std::vector<Element>& elements, std::uint16_t group,
                              std::uint16_t element, const char* vr,
                              const std::vector<std::uint8_t>& value) {
  Element item;
  item.group = group;
  item.element = element;
  item.vr = vr;
  item.value = value;
  elements.push_back(item);
}

inline void addCommandU16(std::vector<Element>& elements, std::uint16_t element,
                          std::uint16_t value) {
  std::vector<std::uint8_t> bytes;
  putU16(bytes, value);
  addCommandElement(elements, 0x0000, element, "US", bytes);
}

inline void addCommandText(std::vector<Element>& elements, std::uint16_t element,
                           const char* vr, const std::string& value) {
  std::vector<std::uint8_t> bytes(value.begin(), value.end());
  if (bytes.size() % 2 != 0) bytes.push_back(std::string(vr) == "UI" ? '\0' : ' ');
  addCommandElement(elements, 0x0000, element, vr, bytes);
}

inline std::vector<std::uint8_t> buildCommand(std::uint16_t field, std::uint16_t messageId,
                                              const std::string& sopClass, bool hasDataset,
                                              const std::vector<Element>& extra,
                                              bool withPriority = true,
                                              bool withMessageId = true) {
  std::vector<Element> elements;
  addCommandText(elements, 0x0002, "UI", sopClass);
  addCommandU16(elements, 0x0100, field);
  // PS3.7: *-RSP несут (0000,0120) Message ID Being Responded To, а (0000,0110)
  // и (0000,0700) определены только в запросах.
  if (withMessageId) addCommandU16(elements, 0x0110, messageId);
  addCommandU16(elements, 0x0800, hasDataset ? 0x0000 : 0x0101);
  // Priority определён не во всех операциях: C-ECHO обходится без него,
  // иначе строгие узлы считают командный набор недопустимым.
  if (withPriority) addCommandU16(elements, 0x0700, 0x0000);
  for (const Element& item : extra) elements.push_back(item);
  // DICOM PS3.5: элементы набора данных идут по возрастанию тега; строгие
  // узлы (PACS_A/W/C Jemys Medical) без этого рвут ассоциацию A-ABORT.
  std::stable_sort(elements.begin(), elements.end(), [](const Element& a, const Element& b) {
    return (static_cast<std::uint32_t>(a.group) << 16 | a.element) <
           (static_cast<std::uint32_t>(b.group) << 16 | b.element);
  });
  // Group Length считается по остальным элементам командного набора.
  std::vector<std::uint8_t> rest = encodeImplicit(elements);
  std::vector<Element> all;
  std::vector<std::uint8_t> lengthBytes;
  putU32(lengthBytes, static_cast<std::uint32_t>(rest.size()));
  addCommandElement(all, 0x0000, 0x0000, "UL", lengthBytes);
  for (const Element& item : elements) all.push_back(item);
  return encodeImplicit(all);
}

}  // namespace pacs_detail
}  // namespace pet
