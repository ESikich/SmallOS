#include "block.h"

int block_read(block_device_t* dev, u32 lba, u32 count, void* buf) {
    if (!dev || !dev->read || !buf || dev->sector_size == 0u || count == 0u) {
        return 0;
    }
    if (dev->sector_count != 0u &&
        (lba >= dev->sector_count || count > dev->sector_count - lba)) {
        return 0;
    }
    return dev->read(dev, lba, count, buf);
}

int block_write(block_device_t* dev, u32 lba, u32 count, const void* buf) {
    if (!dev || !dev->write || !buf || dev->sector_size == 0u ||
        count == 0u || dev->read_only) {
        return 0;
    }
    if (dev->sector_count != 0u &&
        (lba >= dev->sector_count || count > dev->sector_count - lba)) {
        return 0;
    }
    return dev->write(dev, lba, count, buf);
}

int block_flush(block_device_t* dev) {
    if (!dev) return 0;
    if (!dev->flush || dev->read_only) return 1;
    return dev->flush(dev);
}

void block_acquire(block_device_t* dev) {
    if (dev && dev->acquire) dev->acquire(dev);
}

void block_release(block_device_t* dev) {
    if (dev && dev->release) dev->release(dev);
}

int block_busy(block_device_t* dev) {
    return dev && dev->busy && dev->busy(dev);
}
