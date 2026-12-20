/**
 * @file src/phone_motion.cpp
 * @brief Hands the phone's motion to emulators on this PC (htpc).
 */
// standard includes
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <thread>

// lib includes
#include <boost/asio.hpp>
#include <boost/crc.hpp>

// local includes
extern "C" {
#include <moonlight-common-c/src/Limelight.h>
}

#include "logging.h"
#include "phone_motion.h"

namespace phone_motion {
  using namespace std::literals;
  namespace asio = boost::asio;
  using asio::ip::udp;
  using clock_t = std::chrono::steady_clock;

  namespace {
    constexpr std::uint16_t VERSION = 1001;
    constexpr std::uint32_t TYPE_VERSION = 0x100000;
    constexpr std::uint32_t TYPE_PORTS = 0x100001;
    constexpr std::uint32_t TYPE_DATA = 0x100002;
    constexpr std::size_t HEADER = 20;  ///< Magic, version, length, checksum, id and message type.
    constexpr float EARTH_G = 9.80665f;
    constexpr std::uint16_t RATE = 100;
    constexpr auto READER_TIMEOUT = 5s;  ///< How long a program gets motion after it last asked, as the protocol says.
    constexpr auto ASK_AGAIN = 1s;  ///< A request sent before the client was ready is lost, so it's sent again.

    std::uint32_t crc32(std::string_view bytes) {
      boost::crc_32_type crc;
      crc.process_bytes(bytes.data(), bytes.size());
      return crc.checksum();
    }

    template<class T>
    void put(std::string &out, T value) {
      out.append((const char *) &value, sizeof(value));
    }

    template<class T>
    T get(std::string_view bytes, std::size_t at) {
      T value;
      std::memcpy(&value, bytes.data() + at, sizeof(value));
      return value;
    }

    /**
     * @brief A whole message. Every number in the protocol is little endian, as on the PCs Sunshine runs on.
     */
    std::string message(std::uint32_t type, std::string_view payload) {
      std::string out = "DSUS";
      put(out, VERSION);
      put(out, (std::uint16_t) (sizeof(type) + payload.size()));
      put(out, std::uint32_t {0});  // The checksum, counted with this at 0
      put(out, std::uint32_t {1});  // This server's id
      put(out, type);
      out += payload;
      auto crc = crc32(out);
      std::memcpy(out.data() + 8, &crc, sizeof(crc));
      return out;
    }

    /**
     * @brief What every answer says about a slot: only the first has a controller, wired and with a full gyro.
     */
    std::string slot(std::uint8_t number) {
      return number ? std::string {(char) number} + std::string(10, '\0') : "\x00\x02\x02\x01\x02\x00\x00\x00\x00\x01\x05"s;
    }

    class server_t {
    public:
      server_t(std::uint16_t port, request_t request):
          request {std::move(request)},
          socket {io, udp::endpoint {asio::ip::address_v4::loopback(), port}} {
        receive();
        thread = std::thread {[this] {
          io.run();
        }};
      }

      ~server_t() {
        io.stop();
        thread.join();
      }

      void rebind(request_t next) {
        asio::post(io, [this, next = std::move(next)]() mutable {
          request = std::move(next);
          last_reading = {};
          last_request = {};
        });
      }

      // The signs are those evdevhook2 gives a DualSense on Linux, so a phone moves a game the same way on every PC
      void reading(std::uint8_t type, float x, float y, float z) {
        asio::post(io, [this, type, x, y, z] {
          if (type == LI_MOTION_TYPE_ACCEL) {
            accel = {-x / EARTH_G, -y / EARTH_G, -z / EARTH_G};
          } else if (type == LI_MOTION_TYPE_GYRO) {
            gyro = {x, -y, -z};
          } else {
            return;
          }
          last_reading = clock_t::now();
          send();
        });
      }

    private:
      void ask(std::uint16_t rate) {
        last_request = clock_t::now();
        BOOST_LOG(info) << "Turning the phone's motion "sv << (rate ? "on"sv : "off"sv);
        request(LI_MOTION_TYPE_ACCEL, rate);
        request(LI_MOTION_TYPE_GYRO, rate);
      }

      void receive() {
        socket.async_receive_from(asio::buffer(input), sender, [this](const boost::system::error_code &failed, std::size_t size) {
          if (failed == asio::error::operation_aborted) {
            return;
          }
          // Windows reports a program that went away as an error here, and the next message is fine
          if (!failed) {
            handle({input.data(), size});
          }
          receive();
        });
      }

      void handle(std::string_view bytes) {
        if (bytes.size() < HEADER || !bytes.starts_with("DSUC")) {
          return;
        }
        auto payload = bytes.substr(HEADER);
        switch (get<std::uint32_t>(bytes, 16)) {
          case TYPE_VERSION:
            answer(message(TYPE_VERSION, {(const char *) &VERSION, sizeof(VERSION)}), sender);
            break;
          case TYPE_PORTS:
            if (payload.size() >= 4) {
              auto count = std::min<std::size_t>({get<std::uint32_t>(payload, 0), payload.size() - 4, 4});
              for (auto number : payload.substr(4, count)) {
                answer(message(TYPE_PORTS, slot((std::uint8_t) number) + '\0'), sender);
              }
            }
            break;
          case TYPE_DATA:
            // The first bit of the flags asks for one slot, and this server has only the first
            if (payload.size() >= 2 && (!(payload[0] & 1) || !payload[1])) {
              auto now = clock_t::now();
              readers[sender] = now;
              if (now - last_reading > ASK_AGAIN && now - last_request > ASK_AGAIN) {
                ask(RATE);
              }
            }
            break;
        }
      }

      void send() {
        std::erase_if(readers, [now = last_reading](const auto &reader) {
          return now - reader.second > READER_TIMEOUT;
        });
        if (readers.empty()) {
          if (last_reading - last_request > ASK_AGAIN) {
            ask(0);
          }
          return;
        }

        auto data = slot(0) + '\x01';
        put(data, ++count);
        data.append(4, '\0');  // Buttons
        data.append(4, '\x80');  // Sticks, centered
        data.append(24, '\0');  // Pressure of each button, and two touches
        put(data, (std::uint64_t) std::chrono::duration_cast<std::chrono::microseconds>(last_reading.time_since_epoch()).count());
        for (auto value : accel) {
          put(data, value);
        }
        for (auto value : gyro) {
          put(data, value);
        }
        auto out = message(TYPE_DATA, data);
        for (const auto &[reader, asked] : readers) {
          answer(out, reader);
        }
      }

      void answer(const std::string &out, const udp::endpoint &reader) {
        boost::system::error_code ignored;
        socket.send_to(asio::buffer(out), reader, 0, ignored);
      }

      request_t request;
      asio::io_context io;
      udp::socket socket;
      udp::endpoint sender;
      std::array<char, 128> input;
      std::map<udp::endpoint, clock_t::time_point> readers;
      std::array<float, 3> accel {0, -1, 0};
      std::array<float, 3> gyro {};
      std::uint32_t count = 0;  ///< Emulators drop a message whose number isn't higher than the last, so it never starts over.
      clock_t::time_point last_reading;
      clock_t::time_point last_request;
      std::thread thread;
    };

    std::unique_ptr<server_t> server;  ///< Only the input thread uses it.
  }  // namespace

  void serve(std::uint16_t port, request_t request) {
    if (server) {
      server->rebind(std::move(request));
      return;
    }
    try {
      server = std::make_unique<server_t>(port, std::move(request));
    } catch (const std::exception &e) {
      BOOST_LOG(error) << "Games can't get the phone's motion, port "sv << port << " isn't free: "sv << e.what();
    }
  }

  void stop() {
    server.reset();
  }

  void reading(std::uint8_t type, float x, float y, float z) {
    if (server) {
      server->reading(type, x, y, z);
    }
  }
}  // namespace phone_motion
