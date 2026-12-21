#include "state.hpp"

std::vector<std::string> g_teleportQueue;
std::unordered_map<uint64_t, int> g_threadIdentity;
std::vector<uint64_t> g_ourClosures;
std::mutex g_stateMutex;
uint64_t g_startTick = 0;
volatile int g_fpsCap = 0;
std::string g_consoleTitle = "bewst.me";
int g_execCount = 0;
