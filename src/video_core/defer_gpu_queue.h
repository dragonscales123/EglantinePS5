// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace Tegra {

#ifdef __PROSPERO__
class DeferGpuQueue {
public:
    DeferGpuQueue();
    ~DeferGpuQueue();
    DeferGpuQueue(const DeferGpuQueue&) = delete;
    DeferGpuQueue& operator=(const DeferGpuQueue&) = delete;
};
#else
struct DeferGpuQueue {
    DeferGpuQueue() {}
};
#endif

}
