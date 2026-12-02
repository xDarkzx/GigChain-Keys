#pragma once

class QSettings;

namespace gigchain::ui {

// After a rename (branding.cmake), copies the settings saved under an
// earlier name into the current, still empty settings, so nothing has to be
// set up again. A remembered setlist whose file was renamed to the current
// extension is found again. Returns true when anything was copied (logged).
// Never overwrites existing settings.
bool carryOverSettings(const QSettings& previous, QSettings& current);

// Tries every earlier name listed in branding.cmake, newest first.
void carryOverPreviousSettings(QSettings& current);

// Settings > General moved from general/… to General/… (#114: in an INI file,
// Linux's, a group named general is written [%General] and read back as
// General). Copies each general/… key still there to General/… unless that is
// set already, then removes the copied one: Mac kept them case-sensitively.
// (Where keys ignore case, Windows' registry, General/… is always set already.)
void moveGeneralSettings(QSettings& settings);

} // namespace gigchain::ui
