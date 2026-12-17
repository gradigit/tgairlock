#include "fixtures.hpp"
#include "ipc.hpp"
#include <arpa/inet.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
int main() {
  {
    int channel[2];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, channel));
    CHECK(ipc::idleChannel(channel[1]));
    CHECK(write(channel[0], "!", 1) == 1);
    CHECK(!ipc::idleChannel(channel[1]));
    char byte;
    CHECK(read(channel[1], &byte, 1) == 1 && byte == '!');
    CHECK(ipc::idleChannel(channel[1]));
    close(channel[0]);
    CHECK(!ipc::idleChannel(channel[1]));
    close(channel[1]);
    CHECK(!ipc::idleChannel(-1));
  }
  {
    int pair[2];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    CHECK(ipc::nonblocking(pair[1]));
    ipc::Requests input;
    std::string body;
    std::jthread producer([&] {
      // First write includes a full frame and the first two bytes of the next.
      auto first = htonl(3);
      auto second = htonl(uint32_t(ipc::limit));
      std::string wire(reinterpret_cast<char *>(&first), 4);
      wire += "one";
      wire.append(reinterpret_cast<char *>(&second), 2);
      CHECK(ipc::transfer(pair[0], wire.data(), wire.size(), true));
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      CHECK(ipc::transfer(pair[0], reinterpret_cast<char *>(&second) + 2, 2,
                          true));
      std::string large(ipc::limit, 'x');
      CHECK(ipc::transfer(pair[0], large.data(), large.size(), true));
      for (int i = 0; i < 1000; i++) {
        auto s = std::to_string(i);
        CHECK(ipc::sendFrame(pair[0], s));
      }
      shutdown(pair[0], SHUT_WR);
    });
    CHECK(input.read(pair[1], body) && body == "one");
    CHECK(input.read(pair[1], body) && body == std::string(ipc::limit, 'x'));
    for (int i = 0; i < 1000; i++)
      CHECK(input.read(pair[1], body) && body == std::to_string(i));
    CHECK(!input.read(pair[1], body));
    producer.join();
    close(pair[0]);
    close(pair[1]);
  }
  for (unsigned length : {0u, 4u, 1048577u}) {
    int pair[2];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    CHECK(ipc::nonblocking(pair[1]));
    auto n = htonl(length);
    CHECK(write(pair[0], &n, 4) == 4);
    CHECK(write(pair[0], "ab", 2) == 2);
    shutdown(pair[0], SHUT_WR);
    ipc::Requests input;
    std::string body;
    CHECK(!input.read(pair[1], body));
    close(pair[0]);
    close(pair[1]);
  }
  {
    int pair[2];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    CHECK(ipc::nonblocking(pair[0]));
    std::string body(ipc::limit, 's');
    std::jthread reader([&] { CHECK(ipc::frame(pair[1]) == body); });
    CHECK(ipc::deliver(pair[0], body));
    reader.join();
    CHECK(!ipc::deliver(pair[0], body));
    close(pair[0]);
    close(pair[1]);
  }
  ipc::ReplyLine line;
  for (unsigned size : {1u, 16384u, 16385u, 1048576u, 3u}) {
    int pair[2];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    std::string payload(size, 'q');
    std::jthread writer([&] {
      auto header = htonl(size);
      auto ptr = reinterpret_cast<char *>(&header);
      CHECK(ipc::transfer(pair[0], ptr, 1, true));
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      CHECK(ipc::transfer(pair[0], ptr + 1, 3, true));
      CHECK(ipc::transfer(pair[0], payload.data(), payload.size(), true));
    });
    CHECK(line.read(pair[1]) == payload + "\n");
    writer.join();
    close(pair[0]);
    close(pair[1]);
  }
  for (unsigned size : {0u, 1u, 4u, 1048577u}) {
    int pair[2];
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    auto header = htonl(size);
    char wire[6] = {};
    std::memcpy(wire, &header, 4);
    CHECK(write(pair[0], wire, sizeof wire) == sizeof wire);
    shutdown(pair[0], SHUT_WR);
    CHECK(line.read(pair[1]).empty());
    close(pair[0]);
    close(pair[1]);
  }
  for (unsigned size : {0u, 2u, 4u, 1048577u}) {
    int f[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, f) == 0);
    auto header = htonl(size);
    CHECK(write(f[0], &header, 4) == 4);
    CHECK(write(f[0], "{}", 2) == 2);
    shutdown(f[0], SHUT_WR);
    auto body = ipc::frame(f[1]);
    if (size == 2)
      CHECK(body == "{}");
    else
      CHECK(!body);
    close(f[0]);
    close(f[1]);
  }
  int f[2];
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, f) == 0);
  std::string body(ipc::limit, 'x');
  std::jthread writer([&] { CHECK(ipc::sendFrame(f[0], body)); });
  CHECK(ipc::frame(f[1]) == body);
  writer.join();
  body.push_back('!');
  CHECK(!ipc::sendFrame(f[0], body));
  close(f[0]);
  close(f[1]);
}
