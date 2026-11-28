#include "signal_server.h"
#include "log.h"

#include <iostream>

int main(int argc, char** argv) {
  // 用法: credential_server_fixture <端口> <目录> [tls|plain]，默认 tls。
  if (argc != 3 && argc != 4) return 2;
  const bool tls = argc == 3 || std::string(argv[3]) != "plain";
  try {
    InitLogger(std::string(argv[2]) + "/logs");
    SignalServer server(static_cast<uint16_t>(std::stoi(argv[1])), argv[2],
                        std::string(argv[2]) + "/test.db", tls);
    server.Run();
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
