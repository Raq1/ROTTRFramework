#pragma once

#include <Windows.h>

namespace CrashDiagnostics {



void Install(HMODULE trainerModule);



// (v1.1.0) Whether a fault in the framework's own code is logged too (it is not by default: its guarded reads)
void SetLogOwnFaults(bool on);

void SetBreadcrumb(const char* text);
void SetBreadcrumbf(const char* fmt, ...);
}
