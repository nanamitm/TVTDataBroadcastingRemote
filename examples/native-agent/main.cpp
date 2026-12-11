#include <nlohmann/json.hpp>
#include "RemoteAgent.h"
#include <atomic>
#include <iostream>

namespace {
std::atomic<bool> g_stop{false};
BOOL WINAPI ConsoleHandler(DWORD) {
    g_stop.store(true);
    return TRUE;
}
}

int main() {
    SetConsoleCtrlHandler(ConsoleHandler, TRUE);
    TvtRemote::Agent agent;
    agent.UpdateState("Native C++ TVTest demo", "Native pipe test", true, "demo");
    if (!agent.Start()) return 1;
    while (!g_stop.load()) {
        TvtRemote::Agent::Command command;
        while (agent.Next(command)) {
            std::cout << "key=" << command.key << std::endl;
            agent.Complete(command, true);
        }
        Sleep(25);
    }
    agent.Stop();
    return 0;
}
