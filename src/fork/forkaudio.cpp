/*
    SPDX-FileCopyrightText: 2026 Kdenlive fork (mr-yusuf-sal)
    SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-KDE-Accepted-GPL
*/

#include "forkaudio.h"
#include "core.h"
#include "kdenlivesettings.h"
#include "monitor/monitormanager.h"

#include <QAudioDevice>
#include <QMediaDevices>
#include <QObject>
#include <QTimer>

#include <mlt++/MltConsumer.h>

bool ForkAudio::hasOutput()
{
    if (qEnvironmentVariable("KDENLIVE_FORK_AUDIO") == QLatin1String("none")) {
        // To test, or to work without sound on purpose
        return false;
    }
    return !QMediaDevices::audioOutputs().isEmpty();
}

void ForkAudio::applyDriver(Mlt::Consumer *consumer)
{
    if (!hasOutput()) {
        consumer->set("audio_driver", "dummy");
        return;
    }
    const QString configured = KdenliveSettings::audiodrivername();
    if (configured.isEmpty()) {
        // MLT passes the driver to SDL through the environment, where "dummy" would stay
        qunsetenv("SDL_AUDIODRIVER");
    } else {
        consumer->set("audio_driver", configured.toUtf8().constData());
    }
}

void ForkAudio::watch(QObject *parent)
{
    static bool had = hasOutput();
    auto *devices = new QMediaDevices(parent);
    QObject::connect(devices, &QMediaDevices::audioOutputsChanged, parent, [parent]() {
        // Windows reports a change in several steps: look once it has settled
        QTimer::singleShot(1000, parent, []() {
            const bool has = hasOutput();
            if (has == had) {
                return;
            }
            had = has;
            if (pCore && !pCore->closing && pCore->monitorManager() != nullptr) {
                pCore->monitorManager()->resetConsumers(true);
            }
        });
    });
}
