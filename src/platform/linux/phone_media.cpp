/**
 * @file src/platform/linux/phone_media.cpp
 * @brief The phone's microphone as a PulseAudio sink's input, and its cameras as v4l2loopback devices (htpc).
 */
// standard includes
#include <array>
#include <cerrno>
#include <cstring>
#include <string>
#include <thread>

// platform includes
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <unistd.h>

// lib includes
#include <opus/opus.h>
#include <pulse/pulseaudio.h>

// local includes
#include "src/config.h"
#include "src/logging.h"
#include "src/phone_media.h"
#include "src/utility.h"

namespace phone_media {
  using namespace std::literals;

  namespace {
    constexpr int SAMPLE_RATE = 48000;
    constexpr int FRAME_SAMPLES = 960;
    constexpr std::size_t FRAME_BYTES = FRAME_SAMPLES * sizeof(opus_int16);

    /**
     * @brief Decodes the microphone and plays it into a sink, whose monitor is the microphone games record.
     *
     * The stream is pinned to that sink. PipeWire otherwise plays a stream whose sink is missing or goes away on the
     * default one, which would put the phone's microphone on the TV's speakers.
     */
    class microphone_t {
    public:
      explicit microphone_t(const std::string &sink_name) {
        int status;
        decoder.reset(opus_decoder_create(SAMPLE_RATE, 1, &status));
        loop.reset(pa_threaded_mainloop_new());
        if (!decoder || !loop) {
          BOOST_LOG(error) << "Couldn't prepare the phone's microphone"sv;
          return;
        }
        context.reset(pa_context_new(pa_threaded_mainloop_get_api(loop.get()), "sunshine"));
        pa_context_set_state_callback(context.get(), signal<pa_context>, loop.get());
        if (pa_context_connect(context.get(), nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0 || pa_threaded_mainloop_start(loop.get()) < 0) {
          BOOST_LOG(error) << "Couldn't reach the sound server for the phone's microphone: "sv << pa_strerror(pa_context_errno(context.get()));
          return;
        }

        lock_t lock {loop.get()};
        while (pa_context_get_state(context.get()) != PA_CONTEXT_READY) {
          if (!PA_CONTEXT_IS_GOOD(pa_context_get_state(context.get()))) {
            BOOST_LOG(error) << "Couldn't reach the sound server for the phone's microphone: "sv << pa_strerror(pa_context_errno(context.get()));
            return;
          }
          pa_threaded_mainloop_wait(loop.get());
        }

        pa_sample_spec spec {PA_SAMPLE_S16NE, SAMPLE_RATE, 1};
        // Starts with two frames in hand to ride out uneven arrival over WiFi, and holds four at most, so dropping one
        // when it's full still leaves sound to play
        pa_buffer_attr buffer {
          .maxlength = std::uint32_t(-1),
          .tlength = std::uint32_t(FRAME_BYTES * 4),
          .prebuf = std::uint32_t(FRAME_BYTES * 2),
          .minreq = std::uint32_t(FRAME_BYTES / 4),
          .fragsize = std::uint32_t(-1),
        };
        stream.reset(pa_stream_new(context.get(), "phone-microphone", &spec, nullptr));
        pa_stream_set_state_callback(stream.get(), signal<pa_stream>, loop.get());
        pa_stream_connect_playback(stream.get(), sink_name.c_str(), &buffer, PA_STREAM_DONT_MOVE, nullptr, nullptr);
        while (pa_stream_get_state(stream.get()) == PA_STREAM_CREATING) {
          pa_threaded_mainloop_wait(loop.get());
        }
        auto device = pa_stream_get_state(stream.get()) == PA_STREAM_READY ? pa_stream_get_device_name(stream.get()) : nullptr;
        open = device && device == sink_name;
        if (!open) {
          BOOST_LOG(error) << "The phone microphone's sink ["sv << sink_name << "] isn't there"sv;
        }
      }

      ~microphone_t() {
        // Its thread ends first, and then nothing else uses the stream and the context
        if (loop) {
          pa_threaded_mainloop_stop(loop.get());
        }
      }

      bool ready() const {
        return open;
      }

      void play(std::string_view opus) {
        std::array<opus_int16, FRAME_SAMPLES> pcm;
        auto samples = opus_decode(decoder.get(), (const unsigned char *) opus.data(), (opus_int32) opus.size(), pcm.data(), pcm.size(), 0);
        if (opus.empty() || samples <= 0) {
          return;
        }
        auto bytes = samples * sizeof(opus_int16);

        lock_t lock {loop.get()};
        if (pa_stream_get_state(stream.get()) != PA_STREAM_READY) {
          return;
        }
        // The phone's clock can run ahead of the sound server's. A frame that finds the buffer full is dropped, so the
        // delay doesn't grow
        auto room = pa_stream_writable_size(stream.get());
        if (room != (std::size_t) -1 && room >= bytes) {
          pa_stream_write(stream.get(), pcm.data(), bytes, nullptr, 0, PA_SEEK_RELATIVE);
        }
      }

    private:
      struct lock_t {
        explicit lock_t(pa_threaded_mainloop *loop):
            loop {loop} {
          pa_threaded_mainloop_lock(loop);
        }

        ~lock_t() {
          pa_threaded_mainloop_unlock(loop);
        }

        pa_threaded_mainloop *loop;
      };

      template<class T>
      static void signal(T *, void *loop) {
        pa_threaded_mainloop_signal((pa_threaded_mainloop *) loop, 0);
      }

      static void close_context(pa_context *context) {
        pa_context_disconnect(context);
        pa_context_unref(context);
      }

      util::safe_ptr<OpusDecoder, opus_decoder_destroy> decoder;
      util::safe_ptr<pa_threaded_mainloop, pa_threaded_mainloop_free> loop;
      util::safe_ptr<pa_context, close_context> context;
      util::safe_ptr<pa_stream, pa_stream_unref> stream;
      bool open = false;
    };

    // From v4l2loopback.h, which distributions don't package
    constexpr std::uint32_t EVENT_CLIENT_USAGE = V4L2_EVENT_PRIVATE_START + 0x08E00000 + 1;

    /**
     * @brief A plain grey 640x480 JPEG. Its only Huffman code is a zero bit, so every block is zeros.
     */
    std::string grey_picture() {
      using namespace std::string_literals;
      const std::string one_code = "\x01"s + std::string(16, '\0');
      return "\xFF\xD8\xFF\xDB\x00\x43\x00"s + std::string(64, '\x01') +
             "\xFF\xC0\x00\x11\x08\x01\xE0\x02\x80\x03\x01\x22\x00\x02\x11\x00\x03\x11\x00"s +
             "\xFF\xC4\x00\x14\x00"s + one_code + "\xFF\xC4\x00\x14\x10"s + one_code +
             "\xFF\xDA\x00\x0C\x03\x01\x00\x02\x00\x03\x00\x00\x3F\x00"s + std::string(1800, '\0') + "\xFF\xD9"s;
    }

    /**
     * @brief Writes a camera's pictures to a v4l2loopback device, and has the phone's camera on only while it is read.
     */
    class camera_t {
    public:
      camera_t(const std::string &path, std::uint8_t sensor, const request_t &request) {
        device = ::open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (device < 0) {
          BOOST_LOG(error) << "Couldn't open the phone camera's device ["sv << path << "]: "sv << strerror(errno);
          return;
        }

        v4l2_format format {};
        format.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
        format.fmt.pix.width = 640;
        format.fmt.pix.height = 480;
        format.fmt.pix.pixelformat = V4L2_PIX_FMT_MJPEG;
        format.fmt.pix.field = V4L2_FIELD_NONE;
        format.fmt.pix.sizeimage = 640 * 480 * 2;
        format.fmt.pix.colorspace = V4L2_COLORSPACE_JPEG;

        v4l2_event_subscription usage {};
        usage.type = EVENT_CLIENT_USAGE;
        usage.flags = V4L2_EVENT_SUB_FL_SEND_INITIAL;

        // Programs see the device as a camera only once a picture was written
        const auto grey = grey_picture();
        if (ioctl(device, VIDIOC_S_FMT, &format) < 0 || write(device, grey.data(), grey.size()) < 0 || ioctl(device, VIDIOC_SUBSCRIBE_EVENT, &usage) < 0) {
          BOOST_LOG(error) << "The phone camera's device ["sv << path << "] isn't a v4l2loopback device: "sv << strerror(errno);
          return;
        }

        wake = eventfd(0, EFD_CLOEXEC);
        thread = std::jthread {[this, sensor, request] {
          watch(sensor, request);
        }};
      }

      ~camera_t() {
        if (thread.joinable()) {
          eventfd_write(wake, 1);
          thread.join();
        }
        if (wake >= 0) {
          ::close(wake);
        }
        if (device >= 0) {
          ::close(device);
        }
      }

      void show(std::string_view jpeg) {
        if (thread.joinable() && write(device, jpeg.data(), jpeg.size()) < 0 && errno != EAGAIN) {
          BOOST_LOG(debug) << "The phone camera's device refused a picture: "sv << strerror(errno);
        }
      }

    private:
      void watch(std::uint8_t sensor, const request_t &request) {
        bool on = false;
        std::array<pollfd, 2> polled {{{device, POLLPRI, 0}, {wake, POLLIN, 0}}};
        while (poll(polled.data(), polled.size(), -1) >= 0 || errno == EINTR) {
          if (polled[1].revents) {
            break;
          }
          v4l2_event event {};
          if (!(polled[0].revents & POLLPRI)) {
            if (polled[0].revents) {
              BOOST_LOG(error) << "The phone camera's device went away"sv;
              break;
            }
            continue;
          }
          while (ioctl(device, VIDIOC_DQEVENT, &event) == 0) {
            if (event.type != EVENT_CLIENT_USAGE) {
              continue;
            }
            std::uint32_t readers;
            std::memcpy(&readers, &event.u, sizeof(readers));
            if (on != (readers > 0)) {
              on = readers > 0;
              request(sensor, on);
            }
          }
        }
      }

      int device = -1;
      int wake = -1;
      std::jthread thread;
    };

    class linux_devices_t: public devices_t {
    public:
      linux_devices_t(std::uint8_t sources, const request_t &request) {
        auto wanted = [sources](std::uint8_t sensor, const std::string &device) {
          return (sources & (1 << (sensor - MICROPHONE))) && !device.empty();
        };
        if (wanted(MICROPHONE, config::audio.phone_microphone)) {
          mic = std::make_unique<microphone_t>(config::audio.phone_microphone);
          if (mic->ready()) {
            request(MICROPHONE, true);
          } else {
            mic.reset();
          }
        }
        if (wanted(CAMERA_FRONT, config::video.phone_camera_front)) {
          front = std::make_unique<camera_t>(config::video.phone_camera_front, CAMERA_FRONT, request);
        }
        if (wanted(CAMERA_BACK, config::video.phone_camera_back)) {
          back = std::make_unique<camera_t>(config::video.phone_camera_back, CAMERA_BACK, request);
        }
      }

      void microphone(std::string_view opus) override {
        if (mic) {
          mic->play(opus);
        }
      }

      void camera(std::string_view payload) override {
        if (payload.empty()) {
          return;
        }
        auto &shown = (std::uint8_t) payload[0] == CAMERA_FRONT ? front : back;
        if (shown) {
          shown->show(payload.substr(1));
        }
      }

    private:
      std::unique_ptr<microphone_t> mic;
      std::unique_ptr<camera_t> front;
      std::unique_ptr<camera_t> back;
    };
  }  // namespace

  std::unique_ptr<devices_t> open(std::uint8_t sources, request_t request) {
    return std::make_unique<linux_devices_t>(sources, request);
  }
}  // namespace phone_media
