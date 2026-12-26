#pragma once
#include "storage.h"
#include "../../engine/policy/cache-capacity.h"
#include <QDir>
#include <QFileInfo>

struct Capacity {
    MEMORYSTATUSEX memory{};
    uint64_t available = 0, fileLimit = 0;
    bool hasDirectory = false;
    explicit Capacity(const QString &path) {
        memory.dwLength = sizeof memory;
        GlobalMemoryStatusEx(&memory);
        if (!QDir::isAbsolutePath(path)) return;
        QFileInfo parent(path);
        while (!parent.exists()) {
            QString next = parent.absolutePath();
            if (next == parent.absoluteFilePath()) return;
            parent.setFile(next);
        }
        if (!parent.isDir()) return;
        auto existing = QDir::toNativeSeparators(parent.absoluteFilePath()).toStdWString();
        hasDirectory = sl_storage_budget(existing.c_str(), &available, &fileLimit);
    }
    uint64_t memoryBudget() const { return sl_memory_budget(&memory); }
    uint64_t maxDisk(qint64 ramMiB) const {
        return sl_l2_mib(fileLimit, sl_after_ram(memoryBudget(), ramMiB));
    }
    QString problem(qint64 ramMiB, qint64 diskMiB, bool newFile) const {
        if (!hasDirectory) return "无法读取缓存目录所在卷的可用空间。";
        if (ramMiB < 0 || uint64_t(ramMiB) > sl_ram_mib(memoryBudget()))
            return "一级缓存超过当前可分配内存，请减少内存用量。";
        if (diskMiB == 0) return {};
        if (diskMiB < SL_OCF_MIN_MIB) return "设为 0 可关闭二级缓存，启用时至少需要 40 MiB。";
        if (diskMiB > INT64_MAX / qint64(SL_MIB) || !sl_format_fits(uint64_t(diskMiB) * SL_MIB))
            return "该容量超过当前 OCF 单个缓存文件可寻址的范围。";
        auto bytes = uint64_t(diskMiB) * SL_MIB;
        if (newFile && bytes > fileLimit) return "二级缓存超过所选卷的可用空间或单文件容量，请减少容量或更换存储盘。";
        if (!sl_cache_line(bytes, sl_after_ram(memoryBudget(), ramMiB)))
            return "可用内存不足以同时容纳一级缓存和二级索引。请减少一级或二级缓存容量。";
        return {};
    }
};
