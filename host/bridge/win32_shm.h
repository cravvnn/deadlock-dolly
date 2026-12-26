#ifndef DOLLY_WIN32_SHM_H
#define DOLLY_WIN32_SHM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Return codes for dolly_win32_shm_* functions. */
#define DOLLY_WIN32_SHM_OK       0
#define DOLLY_WIN32_SHM_ENOSYS  (-1)
#define DOLLY_WIN32_SHM_EINVAL  (-2)
#define DOLLY_WIN32_SHM_EOPEN   (-3)
#define DOLLY_WIN32_SHM_EMAP    (-4)
#define DOLLY_WIN32_SHM_EFULL   (-5)

/* Opens an existing Win32 named file mapping with read/write access. */
int64_t dolly_win32_shm_open(const uint8_t *name, uint64_t name_len, uint64_t size);

/* Creates or opens a pagefile-backed Win32 named file mapping. */
int64_t dolly_win32_shm_create(const uint8_t *name, uint64_t name_len, uint64_t size);

/* Reads len bytes starting at offset from handle into out. */
int32_t dolly_win32_shm_read(int64_t handle, uint64_t offset, uint8_t *out, uint64_t len);

/* Writes len bytes from data into handle starting at offset. */
int32_t dolly_win32_shm_write(int64_t handle, uint64_t offset, const uint8_t *data, uint64_t len);

/* Unmaps and closes handle. */
int32_t dolly_win32_shm_close(int64_t handle);

#ifdef __cplusplus
}
#endif

#endif /* DOLLY_WIN32_SHM_H */
