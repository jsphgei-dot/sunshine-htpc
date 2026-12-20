/**
 * @file src/phone_motion.h
 * @brief The phone's motion as a motion server on this PC (htpc).
 *
 * Azahar, Cemu and other emulators read motion from a cemuhook (DSU) server over UDP on 127.0.0.1. This one hands them
 * the motion of the client's first controller, so no virtual controller is needed, which could take a player's place.
 * The client's sensors are on only while a program asks for motion.
 */
#pragma once

// standard includes
#include <cstdint>
#include <functional>

namespace phone_motion {
  /**
   * @brief Asks the client for a sensor (LI_MOTION_TYPE_ACCEL or LI_MOTION_TYPE_GYRO) this many times a second, 0 for off.
   */
  using request_t = std::function<void(std::uint8_t type, std::uint16_t rate)>;

  /**
   * @brief Serve a connected client's motion. The server starts with the first client and stays for the next ones.
   * @param port The UDP port.
   * @param request Called from the server's thread.
   */
  void serve(std::uint16_t port, request_t request);

  /**
   * @brief Stop the server, when Sunshine ends.
   */
  void stop();

  /**
   * @brief Take one reading from the client. Never blocks.
   * @param type LI_MOTION_TYPE_ACCEL in m/s^2, or LI_MOTION_TYPE_GYRO in degrees a second.
   * @param x The first axis, as a DualSense has it.
   * @param y The second axis.
   * @param z The third axis.
   */
  void reading(std::uint8_t type, float x, float y, float z);
}  // namespace phone_motion
