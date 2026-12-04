/*
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "keylume.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <string>
#include <sys/inotify.h>
#include <unistd.h>
#include <utility>

#include <fcitx-utils/event.h>
#include <fcitx-utils/log.h>
#include <fcitx/action.h>
#include <fcitx/addonmanager.h>
#include <fcitx/candidatelist.h>
#include <fcitx/event.h>
#include <fcitx/icontheme.h>
#include <fcitx/inputmethodentry.h>
#include <fcitx/inputmethodgroup.h>
#include <fcitx/inputmethodmanager.h>
#include <fcitx/inputpanel.h>
#include <fcitx/statusarea.h>
#include <fcitx/text.h>
#include <fcitx/userinterfacemanager.h>

#include "notificationitem_public.h"
#include "waylandim_public.h"
#include "zwp_input_method_v2.h"

namespace keylume {

KeylumeUI::KeylumeUI(fcitx::Instance *instance) : instance_(instance) {
    config_ = loadConfig();
    theme_ = buildTheme(config_);
    backend_ = std::make_unique<WaylandBackend>();
    backend_->setTheme(theme_);
    backend_->setStatusVisible(config_.enabled && config_.showStatus);
    backend_->setWheelPaging(config_.wheelForPaging);

    auto *waylandAddon = instance_->addonManager().addon("wayland", true);
    if (waylandAddon) {
        waylandCreated_ =
            waylandAddon
                ->call<fcitx::IWaylandModule::addConnectionCreatedCallback>(
                    [this](const std::string &name, wl_display *display,
                           fcitx::FocusGroup *) {
                        if (attached_) {
                            return;
                        }
                        WaylandBackend::Callbacks callbacks;
                        callbacks.candidateClicked = [this](int index) {
                            selectCandidate(index);
                        };
                        callbacks.wheel = [this](bool up) { page(up); };
                        callbacks.statusClicked = [this] {
                            cycleInputMethod();
                        };
                        callbacks.onReady = [this] { onWaylandReady(); };
                        displayName_ = name;
                        attached_ = backend_->attach(display,
                                                     std::move(callbacks));
                        if (attached_) {
                            FCITX_INFO()
                                << "keylume: attached to wayland display "
                                << name;
                        }
                    });
        waylandClosed_ =
            waylandAddon->call<
                fcitx::IWaylandModule::addConnectionClosedCallback>(
                [this](const std::string &name, wl_display *) {
                    if (name != displayName_) {
                        return;
                    }
                    FCITX_INFO() << "keylume: wayland display closed: "
                                 << name;
                    attached_ = false;
                    displayName_.clear();
                    panelIC_.unwatch();
                    backend_->detach();
                });
    } else {
        FCITX_WARN() << "keylume: wayland addon is not available";
    }

    eventHandlers_.push_back(instance_->watchEvent(
        fcitx::EventType::FocusGroupFocusChanged,
        fcitx::EventWatcherPhase::Default, [this](fcitx::Event &event) {
            auto &focusEvent =
                static_cast<fcitx::FocusGroupFocusChangedEvent &>(event);
            if (!focusEvent.newFocus()) {
                hidePanel();
            }
        }));
    eventHandlers_.push_back(instance_->watchEvent(
        fcitx::EventType::InputContextDestroyed,
        fcitx::EventWatcherPhase::Default, [this](fcitx::Event &event) {
            auto *contextEvent =
                dynamic_cast<fcitx::InputContextEvent *>(&event);
            if (contextEvent &&
                contextEvent->inputContext() == panelIC_.get()) {
                hidePanel();
            }
        }));

    startConfigWatch();
    portalThemeWatcher_ = std::make_unique<PortalThemeWatcher>(
        &instance_->eventLoop(), [this](bool dark) {
            if (config_.theme == "auto") {
                applyTheme(dark);
            }
        });

    // 状态指示器会在 Wayland globals 就绪（onWaylandReady）或第一次 UI 更新时
    // 刷新；构造期间不访问 InputMethodManager，避免 addon 加载顺序问题。
}

KeylumeUI::~KeylumeUI() {
    portalThemeWatcher_.reset();
    stopConfigWatch();
    setTrayIconEnabled(false);
}

void KeylumeUI::setTrayIconEnabled(bool enabled) {
    if (trayIconEnabled_ == enabled) {
        return;
    }
    auto *notificationItem =
        instance_->addonManager().addon("notificationitem", enabled);
    if (!notificationItem) {
        if (enabled) {
            FCITX_WARN()
                << "keylume: notificationitem addon is not available";
        }
        return;
    }
    if (enabled) {
        notificationItem->call<fcitx::INotificationItem::enable>();
        FCITX_INFO() << "keylume: notification item enabled";
    } else {
        notificationItem->call<fcitx::INotificationItem::disable>();
        FCITX_INFO() << "keylume: notification item disabled";
    }
    trayIconEnabled_ = enabled;
}

void KeylumeUI::update(fcitx::UserInterfaceComponent component,
                       fcitx::InputContext *inputContext) {
    if (!config_.enabled) {
        hidePanel();
        return;
    }
    if (!inputContext) {
        hidePanel();
        return;
    }
    if (component == fcitx::UserInterfaceComponent::StatusArea) {
        refreshStatus();
        return;
    }
    refreshStatus();
    refreshPanel(inputContext);
}

void KeylumeUI::suspend() {
    hidePanel();
    if (backend_) {
        backend_->setStatusVisible(false);
    }
    setTrayIconEnabled(false);
}

void KeylumeUI::resume() {
    if (!config_.enabled) {
        return;
    }
    // 与 classicui 一样在 resume 中启用托盘。此时 addon 加载已完成，
    // 不会触发 AddonManager::loadAddons 的不可重入保护。
    setTrayIconEnabled(true);
    backend_->setStatusVisible(config_.showStatus);
    refreshStatus();
}

void KeylumeUI::applyTheme(std::optional<bool> darkOverride) {
    theme_ = buildTheme(config_, darkOverride);
    backend_->setTheme(theme_);
    if (!config_.enabled) {
        backend_->setStatusVisible(false);
        hidePanel();
        return;
    }
    backend_->setStatusVisible(config_.showStatus);
    refreshStatus();
    if (auto *inputContext = instance_->mostRecentInputContext()) {
        refreshPanel(inputContext);
    }
}

void KeylumeUI::reloadConfig() {
    const bool wasEnabled = config_.enabled;
    config_ = loadConfig();
    backend_->setWheelPaging(config_.wheelForPaging);
    if (config_.enabled != wasEnabled) {
        // 重新评估 UI 可用性：关闭时切到下一个 UI（通常是 classicui），
        // 重新开启时切回 keylume。两者都不需要重启 fcitx5。
        instance_->userInterfaceManager().updateAvailability();
    }
    applyTheme();
}

void KeylumeUI::startConfigWatch() {
    if (configWatch_) {
        return;
    }

    const std::filesystem::path path(configPath());
    const std::string directory = path.parent_path().string();
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0) {
        FCITX_WARN() << "keylume: inotify_init1 failed: "
                     << std::strerror(errno);
        return;
    }
    if (inotify_add_watch(fd, directory.c_str(),
                          IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE |
                              IN_DELETE | IN_MOVED_FROM) < 0) {
        FCITX_WARN() << "keylume: cannot watch " << directory << ": "
                     << std::strerror(errno);
        ::close(fd);
        return;
    }

    configWatchFd_ = fd;
    configWatchName_ = path.filename().string();
    configWatch_ = instance_->eventLoop().addIOEvent(
        fd, fcitx::IOEventFlag::In,
        [this](fcitx::EventSourceIO *, int watchFd, fcitx::IOEventFlags) {
            bool changed = false;
            alignas(struct inotify_event) char buffer[4096];
            for (;;) {
                ssize_t length = ::read(watchFd, buffer, sizeof(buffer));
                if (length <= 0) {
                    break;
                }
                for (char *cursor = buffer; cursor < buffer + length;) {
                    auto *event =
                        reinterpret_cast<struct inotify_event *>(cursor);
                    if (event->len > 0 && configWatchName_ == event->name) {
                        changed = true;
                    }
                    cursor += sizeof(struct inotify_event) + event->len;
                }
            }
            if (changed) {
                FCITX_INFO()
                    << "keylume: configuration changed, reloading";
                reloadConfig();
            }
            return true;
        });
    if (!configWatch_) {
        ::close(fd);
        configWatchFd_ = -1;
        configWatchName_.clear();
        return;
    }
    FCITX_INFO() << "keylume: watching configuration " << path;
}

void KeylumeUI::stopConfigWatch() {
    configWatch_.reset();
    if (configWatchFd_ >= 0) {
        ::close(configWatchFd_);
        configWatchFd_ = -1;
    }
    configWatchName_.clear();
}

void KeylumeUI::onWaylandReady() {
    FCITX_INFO() << "keylume: wayland backend ready";
    refreshStatus();
    if (auto *inputContext = instance_->mostRecentInputContext()) {
        refreshPanel(inputContext);
    }
}

void KeylumeUI::refreshStatus() {
    if (!config_.enabled || !backend_) {
        return;
    }
    auto [text, active] = statusInfo(instance_->mostRecentInputContext());
    backend_->setStatus(text, active);
}

void KeylumeUI::refreshPanel(fcitx::InputContext *inputContext) {
    if (!config_.enabled || !attached_ || !backend_) {
        hidePanel();
        return;
    }
    if (!inputContext) {
        hidePanel();
        return;
    }
    // MVP 只支持 Wayland input-method-v2 上下文；XWayland/XIM 暂不显示候选窗。
    if (inputContext->frontendName() != "wayland_v2" ||
        !isOurDisplay(inputContext)) {
        hidePanel();
        return;
    }
    PanelView view = buildView(inputContext);
    if (view.empty()) {
        hidePanel();
        return;
    }
    auto *im = inputMethodFor(inputContext);
    if (!im) {
        hidePanel();
        return;
    }
    panelIC_ = inputContext->watch();
    backend_->showPanel(view, inputContext->scaleFactor(), im, inputContext);
}

void KeylumeUI::hidePanel() {
    if (backend_) {
        backend_->hidePanel();
    }
    panelIC_.unwatch();
}

// 输入法切换提示由 fcitx5 以 overlayMessage 文本下发，本身不带图标信息。
// 这里查询当前输入法的 Icon= 并解析成 PNG 路径，供面板绘制图标；找不到
// 图标时继续显示文字。
static std::string inputMethodIconPath(fcitx::Instance *instance) {
    if (!instance) {
        return {};
    }
    const auto name = instance->currentInputMethod();
    if (name.empty()) {
        return {};
    }
    const auto *entry = instance->inputMethodManager().entry(name);
    if (!entry || entry->icon().empty()) {
        return {};
    }

    const auto iconName = fcitx::IconTheme::iconName(entry->icon());
    if (iconName.empty()) {
        return {};
    }
    const auto themeName = fcitx::IconTheme::defaultIconThemeName();
    fcitx::IconTheme iconTheme(themeName.empty() ? "hicolor" : themeName);
    const auto path = iconTheme.findIconPath(iconName, 48, 1, {".png"});
    return path.empty() ? std::string{} : path.string();
}

PanelView KeylumeUI::buildView(fcitx::InputContext *inputContext) const {
    PanelView view;
    const auto &inputPanel = inputContext->inputPanel();
    if (inputPanel.empty()) {
        if (!inputPanel.overlayMessage().empty()) {
            auto overlay = instance_
                               ->outputFilter(inputContext,
                                              inputPanel.overlayMessage())
                               .toString();
            view.overlayIcon = inputMethodIconPath(instance_);
            if (view.overlayIcon.empty()) {
                view.overlay = std::move(overlay);
            }
        }
        return view;
    }

    view.preedit = instance_
                       ->outputFilter(inputContext, inputPanel.preedit())
                       .toString();
    view.auxUp = instance_
                     ->outputFilter(inputContext, inputPanel.auxUp())
                     .toString();
    view.auxDown = instance_
                       ->outputFilter(inputContext, inputPanel.auxDown())
                       .toString();

    auto candidateList = inputPanel.candidateList();
    if (!candidateList) {
        return view;
    }

    // 与 classicui 一致：引擎（如青简）的 layoutHint 覆盖 UI 配置里的默认
    // 排布，NotSet 时才使用 Orientation。
    switch (candidateList->layoutHint()) {
    case fcitx::CandidateLayoutHint::Vertical:
        view.layoutHint = LayoutHint::Vertical;
        break;
    case fcitx::CandidateLayoutHint::Horizontal:
        view.layoutHint = LayoutHint::Horizontal;
        break;
    case fcitx::CandidateLayoutHint::NotSet:
        view.layoutHint = LayoutHint::NotSet;
        break;
    }

    for (int i = 0; i < candidateList->size(); ++i) {
        const auto &word = candidateList->candidate(i);
        if (word.isPlaceHolder()) {
            continue;
        }
        CandidateView candidate;
        candidate.label =
            instance_
                ->outputFilter(inputContext, word.hasCustomLabel()
                                                ? word.customLabel()
                                                : candidateList->label(i))
                .toString();
        candidate.text =
            instance_->outputFilter(inputContext, word.text()).toString();
        candidate.comment =
            instance_->outputFilter(inputContext, word.comment()).toString();
        candidate.selected = (i == candidateList->cursorIndex());
        view.candidates.push_back(std::move(candidate));
    }
    return view;
}

std::pair<std::string, bool>
KeylumeUI::statusInfo(fcitx::InputContext *inputContext) const {
    std::string text;
    bool active = false;

    if (inputContext) {
        const auto &statusArea = inputContext->statusArea();
        active = !statusArea.actions(fcitx::StatusGroup::InputMethod).empty();
        for (auto group : {fcitx::StatusGroup::InputMethod,
                           fcitx::StatusGroup::BeforeInputMethod,
                           fcitx::StatusGroup::AfterInputMethod}) {
            for (auto *action : statusArea.actions(group)) {
                // 只有注册到 UserInterfaceManager 的 action 才有 id，
                // 其余多半是引擎内部临时 action。
                if (!action->id()) {
                    continue;
                }
                auto shortText = action->shortText(inputContext);
                if (!shortText.empty()) {
                    text = shortText;
                    break;
                }
                auto longText = action->longText(inputContext);
                if (!longText.empty()) {
                    text = longText;
                    break;
                }
            }
            if (!text.empty()) {
                break;
            }
        }
        if (!active) {
            active = inputContext->hasFocus();
        }
    }

    if (text.empty()) {
        auto &manager = instance_->inputMethodManager();
        const auto &group = manager.currentGroup();
        auto *entry = manager.entry(group.defaultInputMethod());
        if (entry) {
            text = entry->label();
            if (text.empty()) {
                text = entry->nativeName();
            }
            if (text.empty()) {
                text = entry->name();
            }
        }
    }
    if (text.empty()) {
        text = "EN";
    }
    return {text, active};
}

bool KeylumeUI::isOurDisplay(fcitx::InputContext *inputContext) const {
    // wayland 模块的默认连接名就是空字符串，对应 InputContext::display()
    // 的值 "wayland:"；不能把空名字当成"未连接"。
    const auto display = inputContext->display();
    return display == displayName_ || display == "wayland:" + displayName_;
}

zwp_input_method_v2 *
KeylumeUI::inputMethodFor(fcitx::InputContext *inputContext) {
    auto *waylandim = instance_->addonManager().addon("waylandim", true);
    if (!waylandim) {
        return nullptr;
    }
    // 注意：这里复用了 fcitx5 的 waylandim 内部接口（见 src/zwp_input_method_v2.h）。
    // 该接口不是 fcitx5 的公开 ABI，升级 fcitx5 时需要重新核对。
    auto *im =
        waylandim->call<fcitx::IWaylandIMModule::getInputMethodV2>(inputContext);
    if (!im) {
        return nullptr;
    }
    return static_cast<zwp_input_method_v2 *>(*im);
}

void KeylumeUI::selectCandidate(int index) {
    auto *inputContext = panelIC_.get();
    if (!inputContext) {
        return;
    }
    auto candidateList = inputContext->inputPanel().candidateList();
    if (!candidateList) {
        return;
    }
    int displayIndex = 0;
    for (int i = 0; i < candidateList->size(); ++i) {
        const auto &word = candidateList->candidate(i);
        if (word.isPlaceHolder()) {
            continue;
        }
        if (displayIndex == index) {
            word.select(inputContext);
            inputContext->updateUserInterface(
                fcitx::UserInterfaceComponent::InputPanel, true);
            return;
        }
        ++displayIndex;
    }
}

void KeylumeUI::page(bool forward) {
    auto *inputContext = panelIC_.get();
    if (!inputContext) {
        return;
    }
    auto candidateList = inputContext->inputPanel().candidateList();
    if (!candidateList) {
        return;
    }
    auto *pageable = dynamic_cast<fcitx::PageableCandidateList *>(
        candidateList.get());
    if (!pageable) {
        return;
    }
    if (forward) {
        pageable->next();
    } else {
        pageable->prev();
    }
    inputContext->updateUserInterface(
        fcitx::UserInterfaceComponent::InputPanel, true);
}

void KeylumeUI::cycleInputMethod() {
    auto &manager = instance_->inputMethodManager();
    const auto &group = manager.currentGroup();
    const auto &items = group.inputMethodList();
    if (items.size() < 2) {
        refreshStatus();
        return;
    }
    const std::string current = group.defaultInputMethod();
    std::size_t index = 0;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (items[i].name() == current) {
            index = i;
            break;
        }
    }
    const std::string next = items[(index + 1) % items.size()].name();
    manager.setDefaultInputMethod(next);
    refreshStatus();
}

} // namespace keylume
