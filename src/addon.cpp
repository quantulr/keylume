/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include <fcitx/addonfactory.h>
#include <fcitx/addoninstance.h>
#include <fcitx/addonmanager.h>

#include "keylume.h"

namespace keylume {

class KeylumeFactory final : public fcitx::AddonFactory {
public:
    fcitx::AddonInstance *create(fcitx::AddonManager *manager) override {
        return new KeylumeUI(manager->instance());
    }
};

} // namespace keylume

FCITX_ADDON_FACTORY_V2(keylume, keylume::KeylumeFactory);
