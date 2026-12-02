#include "SettingsMigration.h"

#include "Language.h"

#include "gigchain/core/Branding.h"

#include <QFileInfo>
#include <QLoggingCategory>
#include <QSettings>

Q_DECLARE_LOGGING_CATEGORY(lcUi)

using namespace Qt::StringLiterals;

namespace gigchain::ui {

bool carryOverSettings(const QSettings& previous, QSettings& current)
{
    QStringList have = current.allKeys();
    // (The installer's language alone, general\language as the registry spells it: not settings of this name yet.)
    have.removeIf([](const QString& key) { return key.compare(Language::kSettingKey, Qt::CaseInsensitive) == 0; });
    if (!have.isEmpty()) return false;     // the current name already has settings
    const QStringList keys = previous.allKeys();
    if (keys.isEmpty()) return false;
    for (const QString& key : keys) current.setValue(key, previous.value(key));

    // A remembered setlist may have been renamed to the current extension.
    const QString lastKey = u"session/lastFile"_s;
    const QString last = current.value(lastKey).toString();
    if (!last.isEmpty() && !QFileInfo::exists(last)) {
        for (const QString& extension : branding::previousFileExtensions()) {
            const QString oldSuffix = u"."_s + extension + u".json"_s;
            if (!last.endsWith(oldSuffix, Qt::CaseInsensitive)) continue;
            for (const QString& suffix : {branding::setlistSuffix(), branding::jsonSetlistSuffix()}) {
                const QString renamed = last.left(last.size() - oldSuffix.size()) + suffix;
                if (QFileInfo::exists(renamed)) {
                    current.setValue(lastKey, renamed);
                    break;
                }
            }
        }
    }
    current.sync();
    if (current.status() != QSettings::NoError) {
        qCWarning(lcUi).noquote() << "Could not save the settings carried over from" << previous.fileName();
        return false;
    }
    qCInfo(lcUi).noquote() << "Carried over" << keys.size() << "settings from" << previous.fileName();
    return true;
}

void carryOverPreviousSettings(QSettings& current)
{
    for (const QString& pair : branding::previousSettings()) {
        const QStringList parts = pair.split(u'/');
        if (parts.size() != 2) {
            qCWarning(lcUi).noquote() << "branding.cmake: PRODUCT_PREVIOUS_SETTINGS entry" << pair
                                      << "is not organization/application";
            continue;
        }
        QSettings previous(parts.at(0), parts.at(1));
        if (carryOverSettings(previous, current)) return;
    }
}

core::Result<void> moveGeneralSettings(QSettings& settings)
{
    // (allKeys spells each key as stored: both spellings listed are two keys;
    // only general/ listed while General/ is found is one key that ignores case.)
    const QStringList stored = settings.allKeys();
    QStringList moved;
    for (const QString& name : {u"language"_s, u"tuningHz"_s, u"transpose"_s, u"startInPerform"_s,
                                u"silencePreviousPatch"_s, u"autosaveMinutes"_s}) {
        const QString now = u"General/"_s + name;
        const QString before = u"general/"_s + name;
        if (!stored.contains(before)) continue;
        if (stored.contains(now)) {
            settings.remove(before); // stale beside the one in use
        } else if (!settings.contains(now)) {
            settings.setValue(now, settings.value(before));
            settings.remove(before);
        } else {
            continue; // one key, case ignored
        }
        moved << before;
    }
    if (moved.isEmpty()) return {};
    settings.sync(); // (before status(): a delayed write's error shows)
    if (settings.status() != QSettings::NoError) {
        const QString problem = u"Settings > General could not be saved (%1): it may fall back to defaults"_s
                                    .arg(settings.fileName());
        qCWarning(lcUi).noquote() << problem;
        return core::fail(core::ErrorCode::FileWriteFailed, problem);
    }
    qCInfo(lcUi).noquote() << "Settings: moved to General/:" << moved.join(u", "_s);
    return {};
}

} // namespace gigchain::ui
