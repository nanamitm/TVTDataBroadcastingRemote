#pragma once
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 nanamitm
#include "RemoteAgent.h"
#include <functional>

namespace TvtRemote {
// Owns a separate message-only window so the remote bridge remains available
// when the data-broadcasting renderer is disabled. Construct/use on the UI thread.
class Win32Bridge {
public:
    using State = std::function<nlohmann::json()>;
    using Dispatch = std::function<bool(const std::string&)>;
    // Applies a control such as ("volume", 40). Return false when it cannot be
    // applied now. Advertise supported controls in the state's "controls" object.
    using Control = std::function<bool(const std::string& name, const nlohmann::json& value)>;
    // Returns the channel list (0.6.0) as an array of tuning spaces:
    // [{"space":0,"name":"UHF","channels":[{...}, ...]}, ...]. Spaces without
    // channels are omitted from the reply. Advertise "channel" in controls.
    using ChannelList = std::function<nlohmann::json()>;
    // BonDriver-aware channel list (0.7.0). `driver` is the requested BonDriver
    // file name (empty for the current one). Return either the array above or
    // {"driver":"<listed>","current":"<in use>","drivers":["...",...],"spaces":[...]}.
    using DriverChannelList = std::function<nlohmann::json(const std::string& driver)>;
    ~Win32Bridge() { Stop(); }
    bool Start(HINSTANCE module, State state, Dispatch dispatch,
               const std::wstring& pipe = L"TVTDataBroadcastingRemote-v1") {
        return Start(module, std::move(state), std::move(dispatch), Control{}, ChannelList{}, pipe);
    }
    bool Start(HINSTANCE module, State state, Dispatch dispatch, Control control,
               const std::wstring& pipe = L"TVTDataBroadcastingRemote-v1") {
        return Start(module, std::move(state), std::move(dispatch), std::move(control), ChannelList{}, pipe);
    }
    bool Start(HINSTANCE module, State state, Dispatch dispatch, Control control, ChannelList channels,
               const std::wstring& pipe = L"TVTDataBroadcastingRemote-v1") {
        DriverChannelList list;
        if (channels) list = [channels = std::move(channels)](const std::string&) { return channels(); };
        return Start(module, std::move(state), std::move(dispatch), std::move(control), std::move(list), pipe);
    }
    bool Start(HINSTANCE module, State state, Dispatch dispatch, Control control, DriverChannelList channels,
               const std::wstring& pipe = L"TVTDataBroadcastingRemote-v1") {
        Stop();
        if (!state) return false;
        m_module = module; m_state = std::move(state); m_dispatch = std::move(dispatch);
        m_control = std::move(control); m_channels = std::move(channels);
        static std::atomic<std::uint64_t> classCounter{0};
        m_className = std::wstring(ClassNamePrefix) + std::to_wstring(++classCounter);
        WNDCLASSW wc{}; wc.lpfnWndProc = WindowProc; wc.hInstance = module; wc.lpszClassName = m_className.c_str();
        m_class = RegisterClassW(&wc);
        if (!m_class) { Stop(); return false; }
        m_window = CreateWindowExW(0, m_className.c_str(), L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, module, this);
        if (!m_window) { Stop(); return false; }
        try { Refresh(); }
        catch (...) { Stop(); return false; }
        if (!m_agent.Start(pipe) || !SetTimer(m_window, 1, 50, nullptr)) { Stop(); return false; }
        return true;
    }
    void Stop() {
        if (m_window) KillTimer(m_window, 1);
        m_agent.Stop();
        if (m_window) { DestroyWindow(m_window); m_window = nullptr; }
        if (m_class) { UnregisterClassW(m_className.c_str(), m_module); m_class = 0; }
        m_className.clear();
        m_dispatch = {}; m_control = {}; m_channels = {}; m_state = {}; m_lastState = nullptr; m_lastRefresh = 0;
    }
    // Splits tuning spaces into channelPage bodies that stay well below the
    // 16 KiB message limit. A channel that alone exceeds the budget is dropped.
    static std::vector<nlohmann::json> PaginateChannels(const nlohmann::json& spaces, std::size_t budget = 12000) {
        std::vector<nlohmann::json> pages;
        if (!spaces.is_array()) return pages;
        int order = 0;
        for (const auto& space : spaces) {
            if (order > 255) break;
            if (!space.is_object() || !space.contains("channels") || !space["channels"].is_array() || space["channels"].empty()) continue;
            const int spaceId = ReadInt(space, "space", 0);
            if (spaceId < 0 || spaceId > 255) continue;
            const nlohmann::json base{{"space", spaceId}, {"order", order},
                {"spaceName", ReadString(space, "name", {})}, {"channels", nlohmann::json::array()}};
            const auto overhead = base.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace).size() + 128;
            auto page = base; std::size_t size = overhead;
            const auto beforeCount = pages.size();
            for (const auto& channel : space["channels"]) {
                const auto entry = channel.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace).size() + 1;
                if (overhead + entry > budget) continue;
                if (size + entry > budget || page["channels"].size() >= 200) {
                    pages.push_back(std::move(page)); page = base; size = overhead;
                }
                page["channels"].push_back(channel); size += entry;
            }
            if (!page["channels"].empty()) pages.push_back(std::move(page));
            if (pages.size() > beforeCount) ++order;
        }
        return pages;
    }
    // Builds the reply for a channel list: the BonDriver list (when given)
    // followed by the pages, each tagged with the listed BonDriver.
    static std::vector<nlohmann::json> ChannelReply(const nlohmann::json& list) {
        if (!list.is_object()) return PaginateChannels(list);
        std::vector<nlohmann::json> messages;
        const auto driver = ReadString(list, "driver", {});
        const auto current = ReadString(list, "current", {});
        nlohmann::json drivers = nlohmann::json::array();
        nlohmann::json header{{"type", "channelDrivers"}, {"drivers", drivers}, {"driver", driver}, {"current", current}};
        constexpr std::size_t DriversBudget = 12000;
        if (list.contains("drivers") && list["drivers"].is_array()) {
            for (const auto& name : list["drivers"]) {
                if (!name.is_string() || drivers.size() >= 64) continue;
                drivers.push_back(name);
                header["drivers"] = drivers;
                if (header.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace).size() > DriversBudget) {
                    drivers.erase(drivers.size() - 1);
                    header["drivers"] = drivers;
                    break;
                }
            }
        }
        messages.push_back(std::move(header));
        for (auto& page : PaginateChannels(list.contains("spaces") ? list["spaces"] : nlohmann::json::array())) {
            if (!driver.empty()) page["driver"] = driver;
            messages.push_back(std::move(page));
        }
        return messages;
    }
private:
    static std::string ReadString(const nlohmann::json& o, const char* key, const std::string& fallback) {
        auto it = o.find(key);
        return (it != o.end() && it->is_string()) ? it->get<std::string>() : fallback;
    }
    static bool ReadBool(const nlohmann::json& o, const char* key, bool fallback) {
        auto it = o.find(key);
        return (it != o.end() && it->is_boolean()) ? it->get<bool>() : fallback;
    }
    static int ReadInt(const nlohmann::json& o, const char* key, int fallback) {
        auto it = o.find(key);
        return (it != o.end() && it->is_number_integer()) ? it->get<int>() : fallback;
    }
    void Refresh() {
        if (!m_state) return;
        const auto state = m_state();
        if (!state.is_object()) return;
        if (state != m_lastState) {
            m_agent.UpdateState(ReadString(state, "name", "TVTest"), ReadString(state, "channel", ""),
                ReadBool(state, "enabled", false), ReadString(state, "mode", "bml"), ReadString(state, "targetToken", ""),
                state.contains("controls") && state["controls"].is_object() ? state["controls"] : nlohmann::json());
            m_lastState = state;
        }
        m_lastRefresh = GetTickCount64();
    }
    void Tick() {
        if (m_inTick) return;
        struct TickGuard { bool& flag; ~TickGuard() { flag = false; } } guard{m_inTick};
        m_inTick = true;
        if (GetTickCount64() - m_lastRefresh >= 1000) Refresh();
        Agent::Command command;
        bool controlled = false;
        for (int i = 0; i < 4 && m_window && m_agent.Next(command); ++i) {
            if (command.channels) {
                std::vector<nlohmann::json> pages;
                bool listed = false;
                try { if (m_channels) { pages = ChannelReply(m_channels(command.value.is_string() ? command.value.get<std::string>() : std::string())); listed = true; } }
                catch (...) { OutputDebugStringW(L"[TVTRemote] Channel list failed\n"); }
                m_agent.Reply(command, std::move(pages), listed);
                continue;
            }
            bool dispatched = false;
            try {
                if (command.control.empty()) { if (m_dispatch) dispatched = m_dispatch(command.key); }
                else if (m_control) { dispatched = m_control(command.control, command.value); controlled = true; }
            }
            catch (...) { OutputDebugStringW(L"[TVTRemote] Command dispatch failed\n"); }
            m_agent.Complete(command, dispatched);
        }
        // Report the new caption/volume/channel state promptly instead of on the 1 s poll.
        if (controlled && m_window) Refresh();
    }
    static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            auto* creation = reinterpret_cast<CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
        }
        auto* self = reinterpret_cast<Win32Bridge*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (self && message == WM_TIMER && wparam == 1) {
            try { self->Tick(); } catch (...) { OutputDebugStringW(L"[TVTRemote] UI bridge failed\n"); }
            return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }
    inline static constexpr wchar_t ClassNamePrefix[] = L"TVTDataBroadcastingRemote Plugin Bridge v1 #";
    std::wstring m_className;
    bool m_inTick = false;
    HINSTANCE m_module = nullptr;
    ATOM m_class = 0;
    HWND m_window = nullptr;
    Agent m_agent;
    State m_state;
    Dispatch m_dispatch;
    Control m_control;
    DriverChannelList m_channels;
    nlohmann::json m_lastState;
    ULONGLONG m_lastRefresh = 0;
};
}
