/*
    SPDX-FileCopyrightText: 2026 Kdenlive fork (mr-yusuf-sal)
    SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#pragma once

/** @brief Gives the fork a settings file of its own, kdenlive-forkrc.
 *
 *  On each start Kdenlive writes the paths of its own melt and MLT profiles into its settings.
 *  With one shared kdenliverc the fork left its Craft paths in the settings of the official
 *  install. The first start copies kdenliverc, so nothing has to be set up again.
 */
namespace ForkConfig {
/** @brief Call once in main(), after the application exists and before any setting is read */
void useOwnFile();
} // namespace ForkConfig
