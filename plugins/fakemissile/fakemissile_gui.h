#pragma once
#include "../../src/pluginapi/swplugin_gui.h"

namespace fakemissile_gui {
enum Item {
    title, subtitle, overall, settingsTitle, enableBox, enableHelp, followTitle, trailLabel,
    trailEdit, trailUnit, trailPending, parkTitle, depthLabel, depthEdit, depthUnit, depthPending, depthHelp,
    shipBox, shipHelp, confirm, enterHelp, defaults, saveHelp, feedback,
    statusTitle, providerTitle, providerHelp, providerFirst, providerLast = providerFirst + 2,
    ordersTitle, ordersHelp, ordersFirst, ordersLast = ordersFirst + 2, counts, age,
    applyTitle, applyHelp, applyFirst, applyLast = applyFirst + 3, totals, statusHelp, itemCount
};

SwResult init(SwPluginGuiApi* out);
}
