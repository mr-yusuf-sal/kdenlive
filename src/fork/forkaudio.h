/*
    SPDX-FileCopyrightText: 2026 Kdenlive fork (mr-yusuf-sal)
    SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#pragma once

class QObject;
namespace Mlt {
class Consumer;
}

/** @brief Keeps the monitors alive when the machine has no sound output device.
 *
 *  With no output device (headphones unplugged, no speakers) SDL's WASAPI driver crashes when the
 *  monitor opens its audio device: SDL2.dll reads a null device enumerator. The monitors then use
 *  SDL's "dummy" driver, and go back to the real one when a device appears.
 */
namespace ForkAudio {
/** @brief True when at least one sound output device exists. KDENLIVE_FORK_AUDIO=none in the environment makes it false. */
bool hasOutput();
/** @brief Rebuilds the monitor consumers when the first device appears or the last one goes */
void watch(QObject *parent);
/** @brief Sets the audio driver of an SDL consumer: the configured one, or "dummy" without a device */
void applyDriver(Mlt::Consumer *consumer);
} // namespace ForkAudio
