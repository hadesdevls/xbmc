/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace KODI::PLATFORM::LINUX::HWMON
{

/*!
 * \brief A fan or a temperature of the PC that the kernel gives (hwmon) and that can be named for
 *        certain.
 */
struct Reading
{
  enum class Kind
  {
    BOARD, //!< the temperature of the motherboard; the name is that of the board
    MEMORY, //!< the temperature of a memory module
    FAN, //!< the speed of a fan in turns per minute; the name may be empty
    DRIVE, //!< the temperature of a drive; the name is its model
  };
  Kind kind;
  std::string name;
  double value; //!< degrees Celsius, or turns per minute

  bool operator==(const Reading&) const = default;
};

/*!
 * \brief The fans and temperatures of the PC, read from the hwmon devices that the kernel has.
 *
 * It only reads: nothing is written and no fan is controlled. The drivers of the SATA drives and of
 * the DDR5 memory modules are loaded by nothing else, and are asked for by the first reading that
 * finds one of these in the PC: whoever never looks has neither. Many boards need a driver too, one
 * that has to search the PC for its chip: it is not asked for, and they give nothing here.
 *
 * A chip of a motherboard has inputs that go nowhere on most boards, and they still give a number.
 * So only what names itself is taken: a drive, a memory module, the input that the driver calls the
 * temperature of the board. A number that cannot be one (a driver without a reading gives 0, 127 or
 * a negative one), and one that the driver marks as a fault, is left out. An input of a fan that
 * says 0 is a fan that stands still or a header with nothing on it: it is given only for a graphics
 * card, whose driver has the input because the card has the fan, and for a fan that has turned
 * since Kodi started. The temperatures of the processor and of the graphics have their own lines in
 * Kodi.
 */
class CSensors
{
public:
  //! Loads a driver of the kernel by its name, and returns when it has looked for its devices
  using Loader = std::function<void(const std::string& driver)>;

  explicit CSensors(std::string sys = "/sys", Loader load = {})
    : m_sys(std::move(sys)), m_load(std::move(load))
  {
  }

  //! In the order of Kind, and within one in the order of the kernel. One thread at a time.
  std::vector<Reading> Read()
  {
    LoadDrivers();
    std::vector<Reading> readings;
    for (const auto& device : Devices())
    {
      const std::string chip = Text(device + "/name").value_or("");
      if (chip == "nvme" || chip == "drivetemp")
      {
        const std::string model = Text(device + "/device/model").value_or("");
        const auto celsius = Temperature(device, 1);
        if (celsius && !model.empty())
          readings.push_back({Reading::Kind::DRIVE, model, *celsius});
      }
      else if (chip == "jc42" || chip == "spd5118")
      {
        if (const auto celsius = Temperature(device, 1))
          readings.push_back({Reading::Kind::MEMORY, "RAM", *celsius});
      }
      else
        ReadBoard(device, readings);
      ReadFans(device, chip, readings);
    }
    std::ranges::stable_sort(readings, {}, &Reading::kind);
    return readings;
  }

private:
  static constexpr int CHANNELS = 16;
  static constexpr double TEMPERATURE_MAX = 110.0;
  static constexpr double FAN_MIN = 60.0;
  static constexpr double FAN_MAX = 20000.0;

  //! Asks once for each driver that a device of this PC needs to say its temperature
  void LoadDrivers()
  {
    struct Driver
    {
      const char* name;
      const char* devices;
      const char* attribute;
      std::string_view value;
    };
    // the disks of a SATA port (those of a USB bridge name themselves), and the hub of a DDR5 module
    // that the driver of the bus found by what the firmware says of the memory
    static constexpr std::array<Driver, 2> DRIVERS = {{
        {"drivetemp", "/class/scsi_disk", "/device/vendor", "ATA"},
        {"spd5118", "/bus/i2c/devices", "/name", "spd5118"},
    }};
    if (!m_load)
      return;
    for (const auto& driver : DRIVERS)
    {
      if (m_asked.contains(driver.name))
        continue;
      std::error_code error;
      std::filesystem::directory_iterator it(m_sys + driver.devices, error);
      for (; !error && it != std::filesystem::directory_iterator(); it.increment(error))
      {
        if (Text(it->path().string() + driver.attribute) != driver.value)
          continue;
        m_asked.insert(driver.name);
        m_load(driver.name);
        break;
      }
    }
  }

  //! The hwmon devices, by their number
  std::vector<std::string> Devices() const
  {
    std::vector<std::pair<int, std::string>> found;
    std::error_code error;
    std::filesystem::directory_iterator it(m_sys + "/class/hwmon", error);
    for (; !error && it != std::filesystem::directory_iterator(); it.increment(error))
    {
      const std::string name = it->path().filename().string();
      if (name.starts_with("hwmon"))
        found.emplace_back(std::atoi(name.c_str() + 5), it->path().string());
    }
    std::ranges::sort(found);
    std::vector<std::string> devices;
    std::ranges::transform(found, std::back_inserter(devices),
                           &std::pair<int, std::string>::second);
    return devices;
  }

  //! The first line of an attribute, without the spaces around it; nothing where it cannot be read
  static std::optional<std::string> Text(const std::string& path)
  {
    std::ifstream file(path);
    std::string line;
    if (!std::getline(file, line))
      return std::nullopt;
    constexpr std::string_view SPACE = " \t\r\n";
    const size_t first = line.find_first_not_of(SPACE);
    if (first == std::string::npos)
      return std::string();
    return line.substr(first, line.find_last_not_of(SPACE) - first + 1);
  }

  static std::optional<long> Number(const std::string& path)
  {
    const auto text = Text(path);
    if (!text)
      return std::nullopt;
    long value = 0;
    const char* end = text->data() + text->size();
    const auto [last, error] = std::from_chars(text->data(), end, value);
    if (error != std::errc() || last != end)
      return std::nullopt;
    return value;
  }

  //! \a input is temp1, fan2...: its driver says that it is broken or turned off
  static bool Out(const std::string& input)
  {
    return Number(input + "_fault").value_or(0) != 0 || Number(input + "_enable").value_or(1) == 0;
  }

  static std::optional<double> Temperature(const std::string& device, int channel)
  {
    const std::string input = device + "/temp" + std::to_string(channel);
    const auto millidegrees = Number(input + "_input");
    if (!millidegrees || Out(input))
      return std::nullopt;
    const double celsius = static_cast<double>(*millidegrees) / 1000.0;
    if (celsius <= 0.0 || celsius > TEMPERATURE_MAX)
      return std::nullopt;
    return celsius;
  }

  //! The temperature of the board: the first input with one of the names that drivers give to it
  void ReadBoard(const std::string& device, std::vector<Reading>& readings) const
  {
    static constexpr std::array<std::string_view, 5> NAMES = {
        "SYSTIN", "Motherboard", "Motherboard Temperature", "MB Temperature", "Ambient"};
    for (int channel = 1; channel <= CHANNELS; ++channel)
    {
      const auto label = Text(device + "/temp" + std::to_string(channel) + "_label");
      if (!label || std::ranges::find(NAMES, *label) == NAMES.end())
        continue;
      if (const auto celsius = Temperature(device, channel))
      {
        readings.push_back({Reading::Kind::BOARD, BoardName(*label), *celsius});
        return;
      }
    }
  }

  //! The name of the board as its maker wrote it in the firmware, or the one of the sensor where
  //! the maker left the text of the template
  std::string BoardName(const std::string& sensor) const
  {
    static constexpr std::array<std::string_view, 7> TEMPLATES = {
        "",     "default string", "to be filled by o.e.m.", "not applicable", "not specified",
        "none", "unknown"};
    const std::string name = Text(m_sys + "/class/dmi/id/board_name").value_or("");
    std::string lower = name;
    std::ranges::transform(lower, lower.begin(),
                           [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; });
    return std::ranges::find(TEMPLATES, lower) == TEMPLATES.end() ? name : sensor;
  }

  void ReadFans(const std::string& device, const std::string& chip, std::vector<Reading>& readings)
  {
    static constexpr std::array<std::string_view, 5> GRAPHICS = {"amdgpu", "radeon", "nouveau",
                                                                 "i915", "xe"};
    const bool graphics = std::ranges::find(GRAPHICS, chip) != GRAPHICS.end();
    for (int channel = 1; channel <= CHANNELS; ++channel)
    {
      const std::string input = device + "/fan" + std::to_string(channel);
      const auto turns = Number(input + "_input");
      if (!turns || Out(input))
        continue;
      const auto rpm = static_cast<double>(*turns);
      if (rpm >= FAN_MIN && rpm <= FAN_MAX)
        m_turned.insert(input);
      else if (rpm != 0.0 || !(graphics || m_turned.contains(input)))
        continue;
      readings.push_back(
          {Reading::Kind::FAN, graphics ? "GPU" : Text(input + "_label").value_or(""), rpm});
    }
  }

  std::string m_sys;
  Loader m_load;
  std::set<std::string> m_asked; //!< the drivers that were asked for
  std::set<std::string> m_turned; //!< the fans that have turned
};

/*!
 * \brief The lines that say \a readings: one for the board, one for the memory, one for the fans
 *        (or more, where they do not fit in \a width characters) and one for each drive.
 * \param fans the words before the speeds of the fans
 * \param temperature the text of a temperature in degrees Celsius, in the unit of the user
 */
inline std::vector<std::string> Lines(const std::vector<Reading>& readings,
                                      const std::string& fans,
                                      size_t width,
                                      const std::function<std::string(double)>& temperature)
{
  std::vector<std::string> lines;
  std::optional<Reading::Kind> last;
  for (const auto& reading : readings)
  {
    const bool fan = reading.kind == Reading::Kind::FAN;
    std::string value;
    if (fan)
      value = (reading.name.empty() ? "" : reading.name + " ") +
              std::to_string(static_cast<int>(reading.value)) + " rpm";
    else
      value = temperature(reading.value);
    const bool together = last == reading.kind && reading.kind != Reading::Kind::DRIVE &&
                          reading.kind != Reading::Kind::BOARD;
    if (together && lines.back().size() + 2 + value.size() <= width)
      lines.back() += ", " + value;
    else
      lines.push_back((fan ? fans : reading.name) + ": " + value);
    last = reading.kind;
  }
  return lines;
}

} // namespace KODI::PLATFORM::LINUX::HWMON
