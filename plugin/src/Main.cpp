#include "StripsPlugin.h"

namespace {
StripsPlugin* g_instance = nullptr;
}

void __declspec(dllexport) EuroScopePlugInInit(EuroScopePlugIn::CPlugIn** ppPlugInInstance) {
    g_instance = new StripsPlugin();
    *ppPlugInInstance = g_instance;
}

void __declspec(dllexport) EuroScopePlugInExit() {
    delete g_instance;
    g_instance = nullptr;
}
