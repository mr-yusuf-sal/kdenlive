/*
    SPDX-FileCopyrightText: 2026 Kdenlive fork (mr-yusuf-sal)
    SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#include "forkconfig.h"

#include <KConfig>
#include <QCoreApplication>
#include <QFile>
#include <QStandardPaths>

void ForkConfig::useOwnFile()
{
    if (QCoreApplication::arguments().contains(QStringLiteral("--config"))) {
        // The command line names the file; KConfig reads the option itself
        return;
    }
    const QString name = QStringLiteral("kdenlive-forkrc");
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QString own = folder + QLatin1Char('/') + name;
    if (!QFile::exists(own)) {
        // First start: begin with the settings of the official install
        QFile::copy(folder + QStringLiteral("/kdenliverc"), own);
    }
    KConfig::setMainConfigName(name);
}
