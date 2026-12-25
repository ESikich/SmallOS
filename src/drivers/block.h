#ifndef BLOCK_H
#define BLOCK_H

#include "../kernel/types.h"

typedef struct block_device block_device_t;

typedef int (*block_read_fn)(block_device_t* dev, u32 lba, u32 count, void* buf);
typedef int (*block_write_fn)(block_device_t* dev, u32 lba, u32 count, const void* buf);
typedef int (*block_status_fn)(block_device_t* dev);
typedef void (*block_guard_fn)(block_device_t* dev);

struct block_device {
    const char* name;
    u32 sector_size;
    u32 sector_count;
    int read_only;
    void* ctx;
    block_read_fn read;
    block_write_fn write;
    int boot_media;           /* removable stick the machine booted from */
    /* The rest is optional; a device leaves hooks it does not need at zero. */
    block_status_fn flush;    /* commit the device's own write cache */
    block_guard_fn acquire;   /* own the device across several transfers */
    block_guard_fn release;
    block_status_fn busy;     /* nonzero if acquire would have to wait */
};

int block_read(block_device_t* dev, u32 lba, u32 count, void* buf);
int block_write(block_device_t* dev, u32 lba, u32 count, const void* buf);
int block_flush(block_device_t* dev);
void block_acquire(block_device_t* dev);
void block_release(block_device_t* dev);
int block_busy(block_device_t* dev);

#endif /* BLOCK_H */
