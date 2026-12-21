#pragma once

#include <QSettings>

/// Persistent settings of the AI feature (the application does not set an organization name,
/// so an explicit scope is used instead of a default-constructed QSettings).
#define AI_SETTINGS QSettings aiSettings(QSettings::IniFormat, QSettings::UserScope, "FastBacktestApp", "ai")
