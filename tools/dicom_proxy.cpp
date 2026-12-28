// Отладочный TCP-прокси для DICOM: слушает локальный порт, пересылает байты
// на целевой узел и пишет оба направления в файлы (hex). Нужен, чтобы снять
// точный обмен с PACS, когда он рвёт ассоциацию по непонятной причине.
//
//   dicom-proxy <listen-port> <target-host> <target-port> <log-prefix>
//
// После одного соединения процесс завершается. Логи: <prefix>.c2s.hex и
// <prefix>.s2c.hex.

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket kBad = INVALID_SOCKET;
void closeSock(Socket s) { closesocket(s); }
#else
using Socket = int;
constexpr Socket kBad = -1;
void closeSock(Socket s) { close(s); }
#endif

bool sendAll(Socket s, const std::uint8_t* data, std::size_t size) {
  std::size_t sent = 0;
  while (sent < size) {
#ifdef _WIN32
    const int n = send(s, reinterpret_cast<const char*>(data + sent),
                       static_cast<int>(size - sent), 0);
#else
    const long n = send(s, data + sent, size - sent, MSG_NOSIGNAL);
#endif
    if (n <= 0) return false;
    sent += static_cast<std::size_t>(n);
  }
  return true;
}

void logBytes(const std::string& path, const std::vector<std::uint8_t>& bytes) {
  FILE* file = std::fopen(path.c_str(), "ab");
  if (!file) return;
  for (std::uint8_t byte : bytes) std::fprintf(file, "%02x", byte);
  std::fprintf(file, "\n");
  std::fclose(file);
}

void pump(Socket from, Socket to, const std::string& log) {
  std::vector<std::uint8_t> buffer(65536);
  while (true) {
#ifdef _WIN32
    const int got = recv(from, reinterpret_cast<char*>(buffer.data()),
                         static_cast<int>(buffer.size()), 0);
#else
    const long got = recv(from, buffer.data(), buffer.size(), 0);
#endif
    if (got <= 0) break;
    const std::vector<std::uint8_t> chunk(buffer.begin(), buffer.begin() + got);
    logBytes(log, chunk);
    if (!sendAll(to, chunk.data(), chunk.size())) break;
  }
  closeSock(from);
}

Socket connectTo(const std::string& host, int port) {
#ifdef _WIN32
  WSADATA data{};
  WSAStartup(MAKEWORD(2, 2), &data);
  SOCKET listening = INVALID_SOCKET;
  (void)listening;
#endif
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* result = nullptr;
  if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &result) != 0 ||
      result == nullptr) {
    return kBad;
  }
  Socket socket = ::socket(result->ai_family, result->ai_socktype, result->ai_protocol);
  if (socket == kBad) {
    freeaddrinfo(result);
    return kBad;
  }
  const bool ok = ::connect(socket, result->ai_addr, static_cast<int>(result->ai_addrlen)) == 0;
  freeaddrinfo(result);
  if (!ok) {
    closeSock(socket);
    return kBad;
  }
  return socket;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 5) {
    std::fprintf(stderr, "usage: dicom-proxy <listen-port> <host> <port> <log-prefix>\n");
    return 2;
  }
  const int listenPort = std::atoi(argv[1]);
  const std::string targetHost = argv[2];
  const int targetPort = std::atoi(argv[3]);
  const std::string prefix = argv[4];

#ifdef _WIN32
  WSADATA data{};
  WSAStartup(MAKEWORD(2, 2), &data);
#endif
  Socket listening = ::socket(AF_INET, SOCK_STREAM, 0);
  if (listening == kBad) return 3;
  int reuse = 1;
  setsockopt(listening, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse),
             sizeof(reuse));
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(static_cast<unsigned short>(listenPort));
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(listening, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    std::fprintf(stderr, "bind failed\n");
    return 4;
  }
  if (listen(listening, 1) != 0) return 5;
  std::printf("listening %d -> %s:%d\n", listenPort, targetHost.c_str(), targetPort);
  std::fflush(stdout);
  Socket client = accept(listening, nullptr, nullptr);
  if (client == kBad) return 6;
  Socket server = connectTo(targetHost, targetPort);
  if (server == kBad) {
    std::fprintf(stderr, "connect failed\n");
    return 7;
  }
  std::thread up(pump, client, server, prefix + ".c2s.hex");
  pump(server, client, prefix + ".s2c.hex");
  up.join();
  closeSock(listening);
  std::printf("done\n");
  return 0;
}
