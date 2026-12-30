// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * GeekMagic Open Firmware
 * Copyright (C) 2026 Times-Z
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef BRIGHTNESS_SCHEDULE_H
#define BRIGHTNESS_SCHEDULE_H

#include <cstdint>
#include <ctime>

static constexpr int BRIGHTNESS_DAY_MIN = 1;
static constexpr int BRIGHTNESS_MIN = 0;
static constexpr int BRIGHTNESS_MAX = 100;
static constexpr int MINUTES_PER_DAY = 1440;
static constexpr int UTC_OFFSET_MIN = -720;
static constexpr int UTC_OFFSET_MAX = 840;

/**
 * @brief Brightness settings, the defaults keep the backlight fully on
 */
struct BrightnessSettings {
    uint8_t day = 100;      // percent
    uint8_t night = 20;     // percent, 0 turns the backlight off
    bool schedule = false;  // use the night level between start and end
    uint16_t start = 1320;  // minutes after local midnight (22:00)
    uint16_t end = 420;     // minutes after local midnight (07:00)
    int16_t utcOffset = 0;  // minutes, local time minus UTC
};

/**
 * @brief Check that every value is inside its allowed range
 *
 * @return true if the settings can be applied and saved
 */
constexpr auto brightnessValid(int day, int night, int start, int end, int utcOffset) -> bool {
    return day >= BRIGHTNESS_DAY_MIN && day <= BRIGHTNESS_MAX && night >= BRIGHTNESS_MIN && night <= BRIGHTNESS_MAX &&
           start >= 0 && start < MINUTES_PER_DAY && end >= 0 && end < MINUTES_PER_DAY && utcOffset >= UTC_OFFSET_MIN &&
           utcOffset <= UTC_OFFSET_MAX;
}

/**
 * @brief Convert a UTC epoch to minutes after local midnight
 *
 * @return Minute of the day in range [0, 1439]
 */
constexpr auto localMinuteOfDay(time_t utc, int utcOffset) -> int {
    constexpr int SECONDS_PER_MINUTE = 60;

    return static_cast<int>(((utc / SECONDS_PER_MINUTE) + utcOffset) % MINUTES_PER_DAY);
}

/**
 * @brief Check if a minute is inside the night period, which may cross midnight
 *
 * @return true during the night period, always false when start equals end
 */
constexpr auto isNightMinute(int minute, int start, int end) -> bool {
    return start <= end ? (minute >= start && minute < end) : (minute >= start || minute < end);
}

/**
 * @brief Select the brightness for a given time
 *
 * @param settings Brightness settings
 * @param utc Current UTC epoch
 * @param timeValid false until the clock has been set, the day level is used meanwhile
 *
 * @return Brightness in percent
 */
constexpr auto scheduledBrightness(const BrightnessSettings& settings, time_t utc, bool timeValid) -> uint8_t {
    return settings.schedule && timeValid &&
                   isNightMinute(localMinuteOfDay(utc, settings.utcOffset), settings.start, settings.end)
               ? settings.night
               : settings.day;
}

#endif  // BRIGHTNESS_SCHEDULE_H
