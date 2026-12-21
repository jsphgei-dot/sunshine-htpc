/**
 * @file src/phone_media.h
 * @brief The phone's microphone and cameras as devices on the PC (htpc).
 *
 * moonlight-htpc says which sources the user allows, the PC asks for the ones in use, and the phone then sends them
 * over the encrypted control stream. The PC asks with the set motion event message, with a controller number no gamepad
 * has, so other clients ignore it.
 *
 * Programs on this PC, such as the patched Azahar, take a source over TCP on 127.0.0.1. They send its sensor number, then
 * get a little endian 32 bit size and that many bytes for each 640x480 JPEG or each 20 ms of 48 kHz mono 16 bit sound.
 * A source is on only while a program is connected for it.
 */
#pragma once

// standard includes
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>

// local includes
#include "platform/common.h"

namespace phone_media {
  // moonlight-htpc's htpc_media.c and PhoneMedia.java have the same numbers
  constexpr std::uint16_t PTYPE_SOURCES = 0x5510;  ///< The sources the phone allows, one bit each: 1 << (sensor - MICROPHONE).
  constexpr std::uint16_t PTYPE_MICROPHONE = 0x5511;  ///< One 20 ms Opus frame, 48 kHz mono.
  constexpr std::uint16_t PTYPE_CAMERA = 0x5512;  ///< The camera's sensor number, then one 640x480 JPEG.

  constexpr std::uint16_t CONTROLLER = 0xFFFF;  ///< Controller number in the messages that turn a source on or off.
  constexpr std::uint8_t MICROPHONE = 0x10;  ///< Sensor number of the microphone.
  constexpr std::uint8_t CAMERA_FRONT = 0x11;  ///< Sensor number of the front camera.
  constexpr std::uint8_t CAMERA_BACK = 0x12;  ///< Sensor number of the back camera.

  constexpr std::uint16_t LINK_PORT = 47995;  ///< Where programs on this PC take a source. Azahar's phone_link.cpp has the same number.

  /**
   * @brief Where decoded sound plays, whose other end is a microphone games record.
   */
  class sink_t {
  public:
    virtual ~sink_t() = default;

    /**
     * @brief Play one frame. Never blocks.
     * @param samples 48 kHz mono 16 bit samples.
     */
    virtual void play(std::span<const std::int16_t> samples) = 0;
  };

  /**
   * @brief Open a sound sink by name, or nothing when it isn't there. Only Linux has these.
   * @param name The sink's name.
   */
  std::unique_ptr<sink_t> open_sink(const std::string &name);

  /**
   * @brief Adds the sink named name and the "Phone microphone" that records it, until the result goes, unless the
   * sink is there already. Empty on systems without one.
   */
  std::unique_ptr<platf::deinit_t> add_microphone(const std::string &name);

  /**
   * @brief Turns a source on the phone on or off. Called from any thread.
   */
  using request_t = std::function<void(std::uint8_t sensor, bool on)>;

  /**
   * @brief The PC's side of one phone's microphone and cameras. Closing it ends their thread.
   */
  class devices_t {
  public:
    /**
     * @param sources One bit for each source the phone allows, as in PTYPE_SOURCES.
     * @param request Called when the PC wants a source on or off.
     */
    devices_t(std::uint8_t sources, request_t request);
    ~devices_t();

    /**
     * @brief Take one Opus frame from the phone's microphone. Never blocks.
     * @param opus The encoded frame.
     */
    void microphone(std::string_view opus);

    /**
     * @brief Take one picture from a camera. Never blocks.
     * @param payload The sensor number, then the JPEG.
     */
    void camera(std::string_view payload);

  private:
    struct impl_t;
    std::unique_ptr<impl_t> impl;
  };
}  // namespace phone_media
