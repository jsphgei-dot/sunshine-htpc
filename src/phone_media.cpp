/**
 * @file src/phone_media.cpp
 * @brief Hands the phone's microphone and cameras to programs on this PC (htpc).
 */
// standard includes
#include <algorithm>
#include <array>
#include <deque>
#include <set>
#include <thread>

// lib includes
#include <boost/asio.hpp>
#include <opus/opus.h>

// local includes
#include "config.h"
#include "logging.h"
#include "phone_media.h"
#include "utility.h"

namespace phone_media {
  using namespace std::literals;
  namespace asio = boost::asio;
  using asio::ip::tcp;

  namespace {
    constexpr int SAMPLE_RATE = 48000;
    constexpr int FRAME_SAMPLES = 960;

    using message_t = std::shared_ptr<const std::string>;

    /**
     * @brief The size, then the bytes, as programs on this PC read them.
     */
    message_t message(std::string_view bytes) {
      auto size = (std::uint32_t) bytes.size();
      std::string out;
      out.reserve(4 + bytes.size());
      for (int shift = 0; shift < 32; shift += 8) {
        out += (char) (size >> shift);
      }
      out += bytes;
      return std::make_shared<const std::string>(std::move(out));
    }

    /**
     * @brief One program that takes one source. Only the link's thread uses it.
     */
    struct reader_t {
      explicit reader_t(tcp::socket socket):
          socket {std::move(socket)} {
      }

      tcp::socket socket;
      std::uint8_t sensor = 0;
      std::array<std::uint8_t, 1> input {};
      std::deque<message_t> waiting;  ///< The first one is being written.
    };

    using reader_p = std::shared_ptr<reader_t>;
  }  // namespace

  struct devices_t::impl_t {
    impl_t(std::uint8_t sources, request_t request):
        sources {sources},
        request {std::move(request)} {
      int status;
      decoder.reset(opus_decoder_create(SAMPLE_RATE, 1, &status));

      if (!config::audio.phone_microphone.empty() && allowed(MICROPHONE)) {
        sink = open_sink(config::audio.phone_microphone);
      }
      if (sink) {
        this->request(MICROPHONE, true);
      }

      open();
      thread = std::thread {[this] {
        io.run();
      }};
    }

    // An older session from this phone holds the port until Sunshine ends it, so the link waits for it instead of giving up
    void open() {
      try {
        tcp::endpoint address {asio::ip::address_v4::loopback(), LINK_PORT};
        acceptor.open(address.protocol());
#ifndef _WIN32
        acceptor.set_option(tcp::acceptor::reuse_address(true));
#endif
        acceptor.bind(address);
        acceptor.listen();
        if (waited) {
          BOOST_LOG(info) << "Games can get the phone's cameras again"sv;
          waited = 0;
        }
        accept();
      } catch (const std::exception &e) {
        boost::system::error_code ignored;
        acceptor.close(ignored);
        if (!waited++) {
          BOOST_LOG(warning) << "Games can't get the phone's cameras until port "sv << LINK_PORT << " is free: "sv << e.what();
        }
        retry.expires_after(1s);
        retry.async_wait([this](const boost::system::error_code &stopped) {
          if (!stopped) {
            open();
          }
        });
      }
    }

    ~impl_t() {
      io.stop();
      if (thread.joinable()) {
        thread.join();
      }
    }

    bool allowed(std::uint8_t sensor) const {
      return sensor >= MICROPHONE && sensor <= CAMERA_BACK && (sources & (1 << (sensor - MICROPHONE)));
    }

    void accept() {
      acceptor.async_accept([this](const boost::system::error_code &failed, tcp::socket socket) {
        if (failed == asio::error::operation_aborted) {
          return;
        }
        if (!failed) {
          listen(std::make_shared<reader_t>(std::move(socket)));
        }
        accept();
      });
    }

    // The first byte names the source. A program sends nothing after it, so the next read ends when it goes away
    void listen(const reader_p &reader) {
      asio::async_read(reader->socket, asio::buffer(reader->input), [this, reader](const boost::system::error_code &failed, std::size_t) {
        if (failed || reader->sensor || !allowed(reader->input[0])) {
          drop(reader);
          return;
        }
        reader->sensor = reader->input[0];
        if (!in_use(reader->sensor)) {
          request(reader->sensor, true);
        }
        readers.insert(reader);
        listen(reader);
      });
    }

    bool in_use(std::uint8_t sensor) const {
      return (sensor == MICROPHONE && sink) || std::any_of(readers.begin(), readers.end(), [sensor](const reader_p &reader) {
               return reader->sensor == sensor;
             });
    }

    void drop(const reader_p &reader) {
      boost::system::error_code ignored;
      reader->socket.close(ignored);
      if (readers.erase(reader) && !in_use(reader->sensor)) {
        request(reader->sensor, false);
      }
    }

    // Called from the stream's thread. A program that falls behind misses pictures or sound instead of getting them late
    void send(std::uint8_t sensor, std::string_view bytes) {
      asio::post(io, [this, sensor, sent = message(bytes)] {
        const std::size_t most = sensor == MICROPHONE ? 6 : 2;
        for (const auto &reader : readers) {
          if (reader->sensor != sensor || reader->waiting.size() >= most) {
            continue;
          }
          reader->waiting.push_back(sent);
          if (reader->waiting.size() == 1) {
            write(reader);
          }
        }
      });
    }

    void write(const reader_p &reader) {
      asio::async_write(reader->socket, asio::buffer(*reader->waiting.front()), [this, reader](const boost::system::error_code &failed, std::size_t) {
        if (failed) {
          drop(reader);
          return;
        }
        reader->waiting.pop_front();
        if (!reader->waiting.empty()) {
          write(reader);
        }
      });
    }

    const std::uint8_t sources;
    const request_t request;
    util::safe_ptr<OpusDecoder, opus_decoder_destroy> decoder;
    std::unique_ptr<sink_t> sink;
    asio::io_context io;
    tcp::acceptor acceptor {io};
    asio::steady_timer retry {io};
    int waited = 0;
    std::set<reader_p> readers;
    std::thread thread;
  };

  devices_t::devices_t(std::uint8_t sources, request_t request):
      impl {std::make_unique<impl_t>(sources, std::move(request))} {
  }

  devices_t::~devices_t() = default;

  void devices_t::microphone(std::string_view opus) {
    std::array<opus_int16, FRAME_SAMPLES> pcm;
    if (opus.empty() || !impl->decoder) {
      return;
    }
    auto samples = opus_decode(impl->decoder.get(), (const unsigned char *) opus.data(), (opus_int32) opus.size(), pcm.data(), pcm.size(), 0);
    if (samples <= 0) {
      return;
    }
    if (impl->sink) {
      impl->sink->play({pcm.data(), (std::size_t) samples});
    }
    impl->send(MICROPHONE, {(const char *) pcm.data(), samples * sizeof(opus_int16)});
  }

  void devices_t::camera(std::string_view payload) {
    if (payload.size() > 1) {
      impl->send((std::uint8_t) payload[0], payload.substr(1));
    }
  }

#ifndef __linux__
  std::unique_ptr<sink_t> open_sink(const std::string &) {
    return nullptr;
  }

  std::unique_ptr<platf::deinit_t> add_microphone(const std::string &) {
    return nullptr;
  }
#endif
}  // namespace phone_media
