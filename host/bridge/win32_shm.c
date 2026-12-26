#include "win32_shm.h"

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stddef.h>

#define DOLLY_SHM_MAX_SLOTS 32
#define DOLLY_SHM_MAX_NAME  260

typedef struct dolly_shm_slot {
    HANDLE mapping;
    volatile unsigned char *view;
    uint64_t size;
    int in_use;
} dolly_shm_slot_t;

static SRWLOCK g_shm_lock = SRWLOCK_INIT;
static dolly_shm_slot_t g_shm_slots[DOLLY_SHM_MAX_SLOTS];

static int dolly_utf8_to_wide(const uint8_t *name, uint64_t name_len, wchar_t *out, int out_cap) {
    if (name == NULL || name_len == 0u || name_len >= (uint64_t)out_cap) {
        return 0;
    }
    for (uint64_t i = 0; i < name_len; ++i) {
        if (name[i] == 0u) {
            return 0;
        }
    }
    int wlen = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)name, (int)name_len, out, out_cap - 1);
    if (wlen <= 0) {
        return 0;
    }
    out[wlen] = L'\0';
    return 1;
}

static int64_t dolly_slot_insert(HANDLE mapping, void *view, uint64_t size) {
    AcquireSRWLockExclusive(&g_shm_lock);
    for (int i = 0; i < DOLLY_SHM_MAX_SLOTS; ++i) {
        if (!g_shm_slots[i].in_use) {
            g_shm_slots[i].mapping = mapping;
            g_shm_slots[i].view = (volatile unsigned char *)view;
            g_shm_slots[i].size = size;
            g_shm_slots[i].in_use = 1;
            ReleaseSRWLockExclusive(&g_shm_lock);
            return (int64_t)(i + 1);
        }
    }
    ReleaseSRWLockExclusive(&g_shm_lock);
    return DOLLY_WIN32_SHM_EFULL;
}

static int64_t dolly_open_impl(const uint8_t *name, uint64_t name_len, uint64_t size, int create) {
    wchar_t wname[DOLLY_SHM_MAX_NAME];
    if (size == 0u || !dolly_utf8_to_wide(name, name_len, wname, DOLLY_SHM_MAX_NAME)) {
        return DOLLY_WIN32_SHM_EINVAL;
    }
    HANDLE mapping = NULL;
    if (create) {
        DWORD hi = (DWORD)(size >> 32);
        DWORD lo = (DWORD)(size & 0xFFFFFFFFu);
        mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, hi, lo, wname);
    } else {
        mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, wname);
    }
    if (mapping == NULL) {
        return DOLLY_WIN32_SHM_EOPEN;
    }
    void *view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, (SIZE_T)size);
    if (view == NULL) {
        CloseHandle(mapping);
        return DOLLY_WIN32_SHM_EMAP;
    }
    int64_t handle = dolly_slot_insert(mapping, view, size);
    if (handle < 0) {
        UnmapViewOfFile(view);
        CloseHandle(mapping);
    }
    return handle;
}

int64_t dolly_win32_shm_open(const uint8_t *name, uint64_t name_len, uint64_t size) {
    return dolly_open_impl(name, name_len, size, 0);
}

int64_t dolly_win32_shm_create(const uint8_t *name, uint64_t name_len, uint64_t size) {
    return dolly_open_impl(name, name_len, size, 1);
}

int32_t dolly_win32_shm_read(int64_t handle, uint64_t offset, uint8_t *out, uint64_t len) {
    if (handle < 1 || handle > DOLLY_SHM_MAX_SLOTS || (len > 0u && out == NULL)) {
        return DOLLY_WIN32_SHM_EINVAL;
    }
    AcquireSRWLockShared(&g_shm_lock);
    dolly_shm_slot_t *slot = &g_shm_slots[handle - 1];
    if (!slot->in_use || offset > slot->size || len > slot->size - offset) {
        ReleaseSRWLockShared(&g_shm_lock);
        return DOLLY_WIN32_SHM_EINVAL;
    }
    volatile unsigned char *src = slot->view + offset;
    for (uint64_t i = 0; i < len; ++i) {
        out[i] = src[i];
    }
    MemoryBarrier();
    ReleaseSRWLockShared(&g_shm_lock);
    return DOLLY_WIN32_SHM_OK;
}

int32_t dolly_win32_shm_write(int64_t handle, uint64_t offset, const uint8_t *data, uint64_t len) {
    if (handle < 1 || handle > DOLLY_SHM_MAX_SLOTS || (len > 0u && data == NULL)) {
        return DOLLY_WIN32_SHM_EINVAL;
    }
    AcquireSRWLockShared(&g_shm_lock);
    dolly_shm_slot_t *slot = &g_shm_slots[handle - 1];
    if (!slot->in_use || offset > slot->size || len > slot->size - offset) {
        ReleaseSRWLockShared(&g_shm_lock);
        return DOLLY_WIN32_SHM_EINVAL;
    }
    MemoryBarrier();
    volatile unsigned char *dst = slot->view + offset;
    for (uint64_t i = 0; i < len; ++i) {
        dst[i] = data[i];
    }
    MemoryBarrier();
    ReleaseSRWLockShared(&g_shm_lock);
    return DOLLY_WIN32_SHM_OK;
}

int32_t dolly_win32_shm_close(int64_t handle) {
    if (handle < 1 || handle > DOLLY_SHM_MAX_SLOTS) {
        return DOLLY_WIN32_SHM_EINVAL;
    }
    AcquireSRWLockExclusive(&g_shm_lock);
    dolly_shm_slot_t *slot = &g_shm_slots[handle - 1];
    if (!slot->in_use) {
        ReleaseSRWLockExclusive(&g_shm_lock);
        return DOLLY_WIN32_SHM_EINVAL;
    }
    void *view = (void *)slot->view;
    HANDLE mapping = slot->mapping;
    slot->view = NULL;
    slot->mapping = NULL;
    slot->size = 0u;
    slot->in_use = 0;
    ReleaseSRWLockExclusive(&g_shm_lock);
    UnmapViewOfFile(view);
    CloseHandle(mapping);
    return DOLLY_WIN32_SHM_OK;
}

#else

#include <errno.h>

int64_t dolly_win32_shm_open(const uint8_t *name, uint64_t name_len, uint64_t size) {
    (void)name;
    (void)name_len;
    (void)size;
    errno = ENOSYS;
    return DOLLY_WIN32_SHM_ENOSYS;
}

int64_t dolly_win32_shm_create(const uint8_t *name, uint64_t name_len, uint64_t size) {
    (void)name;
    (void)name_len;
    (void)size;
    errno = ENOSYS;
    return DOLLY_WIN32_SHM_ENOSYS;
}

int32_t dolly_win32_shm_read(int64_t handle, uint64_t offset, uint8_t *out, uint64_t len) {
    (void)handle;
    (void)offset;
    (void)out;
    (void)len;
    errno = ENOSYS;
    return DOLLY_WIN32_SHM_ENOSYS;
}

int32_t dolly_win32_shm_write(int64_t handle, uint64_t offset, const uint8_t *data, uint64_t len) {
    (void)handle;
    (void)offset;
    (void)data;
    (void)len;
    errno = ENOSYS;
    return DOLLY_WIN32_SHM_ENOSYS;
}

int32_t dolly_win32_shm_close(int64_t handle) {
    (void)handle;
    errno = ENOSYS;
    return DOLLY_WIN32_SHM_ENOSYS;
}

#endif /* _WIN32 */
