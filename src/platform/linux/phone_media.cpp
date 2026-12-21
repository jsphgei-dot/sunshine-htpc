/**
 * @file src/platform/linux/phone_media.cpp
 * @brief The phone's microphone as a PulseAudio sink's input (htpc).
 */
// standard includes
#include <string>
#include <vector>

// lib includes
#include <pulse/pulseaudio.h>

// local includes
#include "src/logging.h"
#include "src/phone_media.h"
#include "src/platform/common.h"
#include "src/utility.h"

namespace phone_media {
  using namespace std::literals;

  namespace {
    constexpr int SAMPLE_RATE = 48000;
    constexpr int FRAME_SAMPLES = 960;
    constexpr std::size_t FRAME_BYTES = FRAME_SAMPLES * sizeof(std::int16_t);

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
    void wake(T *, void *loop) {
      pa_threaded_mainloop_signal((pa_threaded_mainloop *) loop, 0);
    }

    void close_context(pa_context *context) {
      pa_context_disconnect(context);
      pa_context_unref(context);
    }

    /**
     * @brief A connection to the sound server with its own thread.
     */
    struct connection_t {
      connection_t() {
        loop.reset(pa_threaded_mainloop_new());
        if (!loop) {
          return;
        }
        context.reset(pa_context_new(pa_threaded_mainloop_get_api(loop.get()), "sunshine"));
        pa_context_set_state_callback(context.get(), wake<pa_context>, loop.get());
        if (pa_context_connect(context.get(), nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0 || pa_threaded_mainloop_start(loop.get()) < 0) {
          return;
        }
        lock_t lock {loop.get()};
        while (pa_context_get_state(context.get()) != PA_CONTEXT_READY) {
          if (!PA_CONTEXT_IS_GOOD(pa_context_get_state(context.get()))) {
            return;
          }
          pa_threaded_mainloop_wait(loop.get());
        }
        ready = true;
      }

      ~connection_t() {
        // Its thread ends first, and then nothing else uses the context
        if (loop) {
          pa_threaded_mainloop_stop(loop.get());
        }
      }

      std::string error() const {
        return context ? pa_strerror(pa_context_errno(context.get())) : "no sound server"s;
      }

      /**
       * @brief Runs an operation and waits for it, with the loop locked by the caller.
       */
      void wait(pa_operation *operation) const {
        while (operation && pa_operation_get_state(operation) == PA_OPERATION_RUNNING) {
          pa_threaded_mainloop_wait(loop.get());
        }
        if (operation) {
          pa_operation_unref(operation);
        }
      }

      util::safe_ptr<pa_threaded_mainloop, pa_threaded_mainloop_free> loop;
      util::safe_ptr<pa_context, close_context> context;
      bool ready = false;
    };

    /**
     * @brief Plays the microphone into a sink, whose monitor is the microphone games record.
     *
     * The stream is pinned to that sink. PipeWire otherwise plays a stream whose sink is missing or goes away on the
     * default one, which would put the phone's microphone on the TV's speakers.
     */
    class microphone_t: public sink_t {
    public:
      explicit microphone_t(const std::string &sink_name) {
        if (!pulse.ready) {
          BOOST_LOG(error) << "Couldn't reach the sound server for the phone's microphone: "sv << pulse.error();
          return;
        }

        lock_t lock {pulse.loop.get()};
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
        stream.reset(pa_stream_new(pulse.context.get(), "phone-microphone", &spec, nullptr));
        pa_stream_set_state_callback(stream.get(), wake<pa_stream>, pulse.loop.get());
        pa_stream_connect_playback(stream.get(), sink_name.c_str(), &buffer, PA_STREAM_DONT_MOVE, nullptr, nullptr);
        while (pa_stream_get_state(stream.get()) == PA_STREAM_CREATING) {
          pa_threaded_mainloop_wait(pulse.loop.get());
        }
        auto device = pa_stream_get_state(stream.get()) == PA_STREAM_READY ? pa_stream_get_device_name(stream.get()) : nullptr;
        open = device && device == sink_name;
        if (!open) {
          BOOST_LOG(error) << "The phone microphone's sink ["sv << sink_name << "] isn't there"sv;
        }
      }

      ~microphone_t() override {
        // The thread ends before the stream goes
        if (pulse.loop) {
          pa_threaded_mainloop_stop(pulse.loop.get());
        }
      }

      bool ready() const {
        return open;
      }

      void play(std::span<const std::int16_t> samples) override {
        lock_t lock {pulse.loop.get()};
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
      connection_t pulse;
      util::safe_ptr<pa_stream, pa_stream_unref> stream;
      bool open = false;
    };

    /**
     * @brief The sink the phone plays into and the "Phone microphone" games record, for as long as Sunshine runs.
     */
    class microphone_devices_t: public platf::deinit_t {
    public:
      explicit microphone_devices_t(const std::string &sink_name) {
        if (!pulse.ready) {
          BOOST_LOG(error) << "Couldn't reach the sound server to add the phone's microphone: "sv << pulse.error();
          return;
        }
        lock_t lock {pulse.loop.get()};
        pulse.wait(pa_context_get_sink_info_by_name(pulse.context.get(), sink_name.c_str(), [](pa_context *, const pa_sink_info *info, int, void *data) {
          auto *self = (microphone_devices_t *) data;
          self->sink_found = self->sink_found || info;
          pa_threaded_mainloop_signal(self->pulse.loop.get(), 0);
        }, this));
        if (sink_found) {
          return;
        }
        // The low priorities keep both from becoming the PC's default speakers and microphone
        load("module-null-sink", "sink_name=" + sink_name + " channels=1 rate=48000 sink_properties='device.description=\"Phone microphone input\" priority.session=1'");
        load("module-remap-source", "source_name=" + sink_name + "_mic master=" + sink_name + ".monitor source_properties='device.description=\"Phone microphone\" priority.session=1'");
        BOOST_LOG(info) << "Added the phone's microphone"sv;
      }

      ~microphone_devices_t() override {
        lock_t lock {pulse.loop.get()};
        for (auto module = modules.rbegin(); module != modules.rend(); ++module) {
          pulse.wait(pa_context_unload_module(pulse.context.get(), *module, [](pa_context *, int, void *loop) {
            pa_threaded_mainloop_signal((pa_threaded_mainloop *) loop, 0);
          }, pulse.loop.get()));
        }
      }

    private:
      void load(const char *module, const std::string &arguments) {
        loaded = PA_INVALID_INDEX;
        pulse.wait(pa_context_load_module(pulse.context.get(), module, arguments.c_str(), [](pa_context *, std::uint32_t index, void *data) {
          auto *self = (microphone_devices_t *) data;
          self->loaded = index;
          pa_threaded_mainloop_signal(self->pulse.loop.get(), 0);
        }, this));
        if (loaded == PA_INVALID_INDEX) {
          BOOST_LOG(error) << "Couldn't load "sv << module << " for the phone's microphone: "sv << pulse.error();
        } else {
          modules.push_back(loaded);
        }
      }

      connection_t pulse;
      std::vector<std::uint32_t> modules;
      bool sink_found = false;
      std::uint32_t loaded = PA_INVALID_INDEX;
    };
  }  // namespace

  std::unique_ptr<platf::deinit_t> add_microphone(const std::string &name) {
    return std::make_unique<microphone_devices_t>(name);
  }

  std::unique_ptr<sink_t> open_sink(const std::string &name) {
    auto sink = std::make_unique<microphone_t>(name);
    if (!sink->ready()) {
      return nullptr;
    }
    return sink;
  }
}  // namespace phone_media
