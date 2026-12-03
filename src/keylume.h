/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * keylume：候选窗 + 常驻状态指示器的 fcitx5 UI addon。
 */
#ifndef KEYLUME_KEYLUME_H
#define KEYLUME_KEYLUME_H

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <fcitx-utils/eventloopinterface.h>
#include <fcitx-utils/handlertable.h>
#include <fcitx-utils/trackableobject.h>
#include <fcitx/addoninstance.h>
#include <fcitx/inputcontext.h>
#include <fcitx/instance.h>
#include <fcitx/userinterface.h>
#include <wayland-client.h>

#include "wayland_public.h"

#include "config.h"
#include "panelview.h"
#include "theme.h"
#include "wayland.h"

struct zwp_input_method_v2;

namespace keylume {

class KeylumeUI final : public fcitx::UserInterface {
public:
    explicit KeylumeUI(fcitx::Instance *instance);
    ~KeylumeUI() override;

    void update(fcitx::UserInterfaceComponent component,
                fcitx::InputContext *inputContext) override;
    bool available() override { return config_.enabled; }
    void suspend() override;
    void resume() override;
    void reloadConfig() override;

private:
    void onWaylandReady();
    void startConfigWatch();
    void stopConfigWatch();
    void applyTheme(std::optional<bool> darkOverride = std::nullopt);
    void refreshStatus();
    void refreshPanel(fcitx::InputContext *inputContext);
    void hidePanel();
    void setTrayIconEnabled(bool enabled);

    PanelView buildView(fcitx::InputContext *inputContext) const;
    std::pair<std::string, bool>
    statusInfo(fcitx::InputContext *inputContext) const;
    bool isOurDisplay(fcitx::InputContext *inputContext) const;

    zwp_input_method_v2 *inputMethodFor(fcitx::InputContext *inputContext);
    void selectCandidate(int index);
    void page(bool forward);
    void cycleInputMethod();

    fcitx::Instance *instance_;
    Config config_;
    Theme theme_;
    std::unique_ptr<WaylandBackend> backend_;

    fcitx::TrackableObjectReference<fcitx::InputContext> panelIC_;
    std::unique_ptr<
        fcitx::HandlerTableEntry<fcitx::WaylandConnectionCreated>>
        waylandCreated_;
    std::unique_ptr<fcitx::HandlerTableEntry<fcitx::WaylandConnectionClosed>>
        waylandClosed_;
    std::vector<std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>>>
        eventHandlers_;

    // 监听配置目录，keylume-settings 保存后立即重载，避免 fcitx5-remote -r。
    std::unique_ptr<fcitx::EventSourceIO> configWatch_;
    int configWatchFd_ = -1;
    std::string configWatchName_;

    std::unique_ptr<PortalThemeWatcher> portalThemeWatcher_;

    std::string displayName_;
    bool attached_ = false;
    bool trayIconEnabled_ = false;
};

} // namespace keylume

#endif // KEYLUME_KEYLUME_H
