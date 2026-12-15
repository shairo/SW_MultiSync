#pragma once
#include "../../src/pluginapi/swplugin_gui.h"

namespace fakemissile_gui {
enum Item {
    title, subtitle, overall, settingsTitle, enableBox, enableHelp, followTitle, trailLabel,
    trailEdit, trailUnit, parkTitle, depthLabel, depthEdit, depthUnit, depthHelp, shipBox,
    shipHelp, staleLabel, staleEdit, staleUnit, defaults, enterHelp, saveHelp, feedback,
    statusTitle, providerTitle, providerHelp, providerFirst, providerLast = providerFirst + 2,
    ordersTitle, ordersHelp, ordersFirst, ordersLast = ordersFirst + 2, counts, age,
    applyTitle, applyHelp, applyFirst, applyLast = applyFirst + 3, totals, statusHelp, itemCount
};

SwResult init(SwPluginGuiApi* out);
}
