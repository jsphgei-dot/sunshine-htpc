/**
 * @file src/phone_media.h
 * @brief The phone's microphone and cameras as devices on the PC (htpc).
 *
 * moonlight-htpc says which sources the user allows, the PC asks for the ones in use, and the phone then sends them
 * over the encrypted control stream. The PC asks with the set motion event message, with a controller number no gamepad
 * has, so other clients ignore it.
 */
#pragma once

// standard includes
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

namespace phone_media {
  // moonlight-htpc's htpc_media.c and PhoneMedia.java have the same numbers
  constexpr std::uint16_t PTYPE_SOURCES = 0x5510;  ///< The sources the phone allows, one bit each: 1 << (sensor - MICROPHONE).
  constexpr std::uint16_t PTYPE_MICROPHONE = 0x5511;  ///< One 20 ms Opus frame, 48 kHz mono.
  constexpr std::uint16_t PTYPE_CAMERA = 0x5512;  ///< The camera's sensor number, then one 640x480 JPEG.

  constexpr std::uint16_t CONTROLLER = 0xFFFF;  ///< Controller number in the messages that turn a source on or off.
  constexpr std::uint8_t MICROPHONE = 0x10;  ///< Sensor number of the microphone.
  constexpr std::uint8_t CAMERA_FRONT = 0x11;  ///< Sensor number of the front camera.
  constexpr std::uint8_t CAMERA_BACK = 0x12;  ///< Sensor number of the back camera.

  /**
   * @brief The PC's side of one phone's microphone and cameras. Closing it ends their threads.
   */
  class devices_t {
  public:
    virtual ~devices_t() = default;

    /**
     * @brief Play one Opus frame into the microphone's sink. Never blocks.
     * @param opus The encoded frame.
     */
    virtual void microphone(std::string_view opus) = 0;

    /**
     * @brief Show one picture on a camera's device.
     * @param payload The sensor number, then the JPEG.
     */
    virtual void camera(std::string_view payload) = 0;
  };

  /**
   * @brief Turns a source on the phone on or off. Called from any thread.
   */
  using request_t = std::function<void(std::uint8_t sensor, bool on)>;

  /**
   * @brief Open the devices named in the config for the sources the phone allows.
   * @param sources One bit for each source, as in PTYPE_SOURCES.
   * @param request Called when the PC wants a source on or off.
   */
  std::unique_ptr<devices_t> open(std::uint8_t sources, request_t request);
}  // namespace phone_media
