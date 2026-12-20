/**
 * @file src/platform/linux/phone_media.cpp
 * @brief The phone's microphone as a PulseAudio sink's input (htpc).
 */
// standard includes
#include <string>

// lib includes
#include <pulse/pulseaudio.h>

// local includes
#include "src/logging.h"
#include "src/phone_media.h"
#include "src/utility.h"

namespace phone_media {
  using namespace std::literals;

  namespace {
    constexpr int SAMPLE_RATE = 48000;
    constexpr int FRAME_SAMPLES = 960;
    constexpr std::size_t FRAME_BYTES = FRAME_SAMPLES * sizeof(std::int16_t);

    /**
     * @brief Plays the microphone into a sink, whose monitor is the microphone games record.
     *
     * The stream is pinned to that sink. PipeWire otherwise plays a stream whose sink is missing or goes away on the
     * default one, which would put the phone's microphone on the TV's speakers.
     */
    class microphone_t: public sink_t {
    public:
      explicit microphone_t(const std::string &sink_name) {
        loop.reset(pa_threaded_mainloop_new());
        if (!loop) {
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

      ~microphone_t() override {
        // Its thread ends first, and then nothing else uses the stream and the context
        if (loop) {
          pa_threaded_mainloop_stop(loop.get());
        }
      }

      bool ready() const {
        return open;
      }

      void play(std::span<const std::int16_t> samples) override {
        lock_t lock {loop.get()};
        if (pa_stream_get_state(stream.get()) != PA_STREAM_READY) {
          return;
        }
        // The phone's clock can run ahead of the sound server's. A frame that finds the buffer full is dropped, so the
        // delay doesn't grow
        auto room = pa_stream_writable_size(stream.get());
        if (room != (std::size_t) -1 && room >= samples.size_bytes()) {
          pa_stream_write(stream.get(), samples.data(), samples.size_bytes(), nullptr, 0, PA_SEEK_RELATIVE);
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

      util::safe_ptr<pa_threaded_mainloop, pa_threaded_mainloop_free> loop;
      util::safe_ptr<pa_context, close_context> context;
      util::safe_ptr<pa_stream, pa_stream_unref> stream;
      bool open = false;
    };
  }  // namespace

  std::unique_ptr<sink_t> open_sink(const std::string &name) {
    auto sink = std::make_unique<microphone_t>(name);
    if (!sink->ready()) {
      return nullptr;
    }
    return sink;
  }
}  // namespace phone_media
